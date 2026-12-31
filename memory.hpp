#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <memory>
#include <mutex>
#include <new>
#include <optional>
#include <utility>

namespace metering
{
using Bytes = std::uint64_t;
struct Row
{
    Bytes live{}, external{}, peak{}, allocations{}, frees{}, failures{};
    Bytes limit{}, pending{}, rejected{}, tracked{}, duplicates{}, stale{};
    Bytes total() const
    {
        return live + external;
    }
};
template <size_t N> struct Snapshot
{
    std::array<Row, N> rows{};
    Bytes current{}, peak{}, pending{}, limit{}, bad_events{};
};

// One domain per host. Drain clients before destruction. Only original live
// pointers can be released; pointer reuse cannot carry a generation.
template <size_t N> class Ledger
{
    static_assert(N > 0);
    static constexpr Bytes ceiling = std::numeric_limits<Bytes>::max();
    // Headers and payload share one allocation. Walk only trusted nodes: an
    // arbitrary caller address is never dereferenced to discover its header.
    struct Block
    {
        Block *next;
        void *payload;
        Bytes bytes;
    };
    static constexpr size_t buckets = 4096;
    struct Source
    {
        Bytes generation{}, revision{}, value{};
    };
    struct alignas(64) Account
    {
        mutable std::mutex mu;
        Bytes spare{};
        Row row;
        std::array<Source, 64> sources{};
        std::array<Block *, buckets> head{};
    };
    std::unique_ptr<Account[]> accounts_{new Account[N]};
    const Bytes limit_;
    // charged includes pending bytes and reclaimable spare credit. Per-owner locks publish rows;
    // atomic arithmetic supplies one total order per counter.
    std::atomic<Bytes> charged_{0};
    alignas(64) std::atomic<Bytes> live_{0}, peak_{0}, bad_{0};
    static constexpr auto relaxed = std::memory_order_relaxed;
    static size_t slot(void *p)
    {
        auto x = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p));
        x ^= x >> 33;
        x *= 0xff51afd7ed558ccdULL;
        return (x ^ (x >> 33)) % buckets;
    }
    bool reserve(Bytes n, Bytes cap)
    {
        auto used = charged_.load(relaxed);
        while (used <= cap && n <= cap - used)
        {
            if (charged_.compare_exchange_weak(used, used + n, relaxed))
                return true;
        }
        return false;
    }
    void fail(size_t owner)
    {
        if (owner >= N)
        {
            bad_.fetch_add(1, relaxed);
            return;
        }
        auto &a = accounts_[owner];
        std::lock_guard<std::mutex> g(a.mu);
        ++a.row.failures;
    }
    void add(Row &r, Bytes n)
    {
        auto now = live_.fetch_add(n, relaxed) + n;
        auto old = peak_.load(relaxed);
        while (old < now && !peak_.compare_exchange_weak(old, now, relaxed))
        {
        }
        r.peak = std::max(r.peak, r.total());
        ++r.allocations;
    }
    void debit(Row &r, Bytes n)
    {
        live_.fetch_sub(n, relaxed);
        charged_.fetch_sub(n, relaxed);
        ++r.frees;
    }
    // Common path locks only the supplied owner. Slow-path lookup never
    // dereferences an untrusted address or holds two account locks.
    Block *unlink(size_t id, void *p, size_t k)
    {
        auto &a = accounts_[id];
        std::lock_guard<std::mutex> guard(a.mu);
        auto link = &a.head[k];
        while (*link && (*link)->payload != p)
            link = &(*link)->next;
        if (!*link)
            return nullptr;
        auto b = *link;
        *link = b->next;
        a.row.live -= b->bytes;
        // Retain only budget credit, never the allocation.
        if (b->bytes <= 65536 - a.spare && (!limit_ || charged_.load(relaxed) <= limit_))
        {
            a.spare += b->bytes;
            live_.fetch_sub(b->bytes, relaxed);
            ++a.row.frees;
        }
        else
            debit(a.row, b->bytes);
        return b;
    }
    // Full snapshots and peak resets acquire accounts in ascending order.
    auto freeze() const
    {
        std::array<std::unique_lock<std::mutex>, N> locks;
        for (size_t i = 0; i < N; ++i)
            locks[i] = std::unique_lock<std::mutex>(accounts_[i].mu);
        return locks;
    }

    void reclaim()
    {
        Bytes unused = 0;
        for (size_t i = 0; i < N; ++i)
            unused += std::exchange(accounts_[i].spare, 0);
        charged_.fetch_sub(unused, relaxed);
    }
    enum class Decision
    {
        Accepted,
        Rejected,
        Pressure
    };
    Decision admit(Account &a, Bytes n)
    {
        auto &r = a.row;
        if (r.limit && (r.total() > r.limit || r.pending > r.limit - r.total() || n > r.limit - r.total() - r.pending))
        {
            ++r.rejected;
            ++r.failures;
            return Decision::Rejected;
        }
        const Bytes local = std::min(a.spare, n);
        if (local != n && !reserve(n - local, limit_ ? limit_ : ceiling))
            return Decision::Pressure;
        a.spare -= local;
        if (r.limit)
            r.pending += n;
        return Decision::Accepted;
    }
    bool begin(Account &a, Bytes n)
    {
        {
            std::lock_guard<std::mutex> lock(a.mu);
            auto result = admit(a, n);
            if (result != Decision::Pressure)
                return result == Decision::Accepted;
        }
        // Drop the owner lock before ordered acquisition. Recheck both
        // limits because releases and external events can race the retry.
        auto locks = freeze();
        reclaim();
        auto result = admit(a, n);
        if (result != Decision::Pressure)
            return result == Decision::Accepted;
        ++a.row.rejected;
        ++a.row.failures;
        return false;
    }

    // External growth may exceed the policy cap. Revoke spare credit
    // before crossing it, revalidating versioned samples under all locks.
    template <class F> auto update(Account &a, F apply)
    {
        {
            std::lock_guard<std::mutex> lock(a.mu);
            if (auto result = apply(false))
                return *result;
        }
        auto locks = freeze();
        reclaim();
        return apply(true).value();
    }

  public:
    explicit Ledger(Bytes limit = 0, const std::array<Bytes, N> &limits = {}) : limit_(limit)
    {
        for (size_t i = 0; i < N; ++i)
            accounts_[i].row.limit = limits[i];
    }
    ~Ledger()
    {
        for (size_t i = 0; i < N; ++i)
            for (auto b : accounts_[i].head)
                while (b)
                {
                    auto next = b->next;
                    std::free(b);
                    b = next;
                }
    }
    Row module(size_t i) const
    {
        if (i >= N)
            return {};
        auto &a = accounts_[i];
        std::lock_guard<std::mutex> g(a.mu);
        return a.row;
    }
    Snapshot<N> snapshot() const
    {
        Snapshot<N> s;
        auto locks = freeze();
        for (size_t i = 0; i < N; ++i)
            s.rows[i] = accounts_[i].row;
        s.limit = limit_;
        s.current = live_.load(relaxed);
        s.peak = peak_.load(relaxed);
        s.pending = charged_.load(relaxed) - s.current;
        for (size_t i = 0; i < N; ++i)
            s.pending -= accounts_[i].spare;
        s.bad_events = bad_.load(relaxed);
        return s;
    }
    void reset_peaks()
    {
        auto locks = freeze();
        peak_.store(live_.load(relaxed), relaxed);
        for (size_t i = 0; i < N; ++i)
            accounts_[i].row.peak = accounts_[i].row.total();
    }
    void *allocate(size_t owner, size_t n, size_t alignment = alignof(std::max_align_t))
    {
        constexpr auto max = std::numeric_limits<size_t>::max();
        if (owner >= N || !n || !alignment || (alignment & (alignment - 1)) ||
            n > max - sizeof(Block) - (alignment - 1))
        {
            fail(owner);
            return nullptr;
        }
        auto &account = accounts_[owner];
        auto &row = account.row;
        if (!begin(account, n))
            return nullptr;
        size_t room = n + alignment - 1;
        auto raw = std::malloc(sizeof(Block) + room);
        if (!raw)
        {
            std::lock_guard<std::mutex> guard(account.mu);
            charged_.fetch_sub(n, relaxed);
            if (row.limit)
                row.pending -= n;
            ++row.failures;
            return nullptr;
        }
        void *p = static_cast<unsigned char *>(raw) + sizeof(Block);
        std::align(alignment, n, p, room);
        auto k = slot(p);
        auto &a = accounts_[owner];
        std::lock_guard<std::mutex> g(a.mu);
        auto &head = a.head[k];
        head = new (raw) Block{head, p, n};
        if (row.limit)
            row.pending -= n;
        a.row.live += n;
        add(a.row, n);
        return p;
    }
    void *zero(size_t owner, size_t count, size_t size)
    {
        if (!size || count > std::numeric_limits<size_t>::max() / size)
        {
            fail(owner);
            return nullptr;
        }
        auto p = allocate(owner, count * size);
        if (p)
            std::memset(p, 0, count * size);
        return p;
    }
    bool release(void *p, size_t owner)
    {
        if (!p)
            return true;
        auto k = slot(p);
        auto b = owner < N ? unlink(owner, p, k) : nullptr;
        if (!b)
        {
            bad_.fetch_add(1, relaxed);
            for (size_t i = 0; i < N && !b; ++i)
                if (i != owner)
                    b = unlink(i, p, k);
        }
        if (!b)
            return false;
        std::free(b);
        return true;
    }
    enum class Update
    {
        Applied,
        Duplicate,
        Stale,
        Conflict,
        Invalid,
        Overflow
    };
    // Absolute bytes per (owner,source). Retain zero samples as tombstones.
    Update report(size_t owner, size_t source, Bytes generation, Bytes revision, Bytes bytes)
    {
        if (owner >= N || source >= accounts_[owner].sources.size() || !generation || !revision)
        {
            bad_.fetch_add(1, relaxed);
            return Update::Invalid;
        }
        auto &a = accounts_[owner];
        return update(a, [&](bool exclusive) -> std::optional<Update> {
            auto &last = a.sources[source];
            auto &r = a.row;
            if (generation < last.generation || (generation == last.generation && revision < last.revision))
            {
                ++r.stale;
                return Update::Stale;
            }
            if (generation == last.generation && revision == last.revision)
            {
                if (last.value != bytes)
                {
                    bad_.fetch_add(1, relaxed);
                    return Update::Conflict;
                }
                ++r.duplicates;
                return Update::Duplicate;
            }
            if (bytes > last.value)
            {
                auto delta = bytes - last.value;
                if (!reserve(delta, exclusive || !limit_ ? ceiling : limit_))
                {
                    if (!exclusive)
                        return std::nullopt;
                    bad_.fetch_add(1, relaxed);
                    return Update::Overflow;
                }
                r.tracked += delta;
                r.external += delta;
                add(r, delta);
            }
            else if (bytes < last.value)
            {
                auto delta = last.value - bytes;
                r.tracked -= delta;
                r.external -= delta;
                debit(r, delta);
            }
            last = {generation, revision, bytes};
            return Update::Applied;
        });
    }
    bool external(size_t owner, Bytes n, bool increase)
    {
        if (owner >= N || !n)
        {
            bad_.fetch_add(1, relaxed);
            return false;
        }
        auto &a = accounts_[owner];
        return update(a, [&](bool exclusive) -> std::optional<bool> {
            auto &r = a.row;
            if (increase)
            {
                if (!reserve(n, exclusive || !limit_ ? ceiling : limit_))
                {
                    if (!exclusive)
                        return std::nullopt;
                    bad_.fetch_add(1, relaxed);
                    return false;
                }
                r.external += n;
                add(r, n);
            }
            else
            {
                if (n > r.external - r.tracked)
                {
                    bad_.fetch_add(1, relaxed);
                    return false;
                }
                r.external -= n;
                debit(r, n);
            }
            return true;
        });
    }
};
} // namespace metering
