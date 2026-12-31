#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <mutex>
#include <unordered_map>

namespace metering
{
using Bytes = std::uint64_t;
struct Row
{
    Bytes live{}, external{}, peak{}, allocations{}, frees{}, failures{};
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

// One ledger per accounting domain. Callers must drain consumers before destruction.
template <size_t N> class Ledger
{
    struct Block
    {
        size_t owner;
        Bytes bytes;
    };
    mutable std::mutex mutex_;
    Snapshot<N> s_;
    std::unordered_map<void *, Block> blocks_;
    static constexpr Bytes ceiling = std::numeric_limits<Bytes>::max();
    void failed(size_t owner)
    {
        if (owner < N)
            ++s_.rows[owner].failures;
        else
            ++s_.bad_events;
    }
    void add(Row &r, Bytes n)
    {
        s_.current += n;
        s_.peak = std::max(s_.peak, s_.current);
        r.peak = std::max(r.peak, r.total());
        ++r.allocations;
    }

  public:
    explicit Ledger(Bytes limit = 0)
    {
        s_.limit = limit;
    }
    ~Ledger()
    {
        for (auto &b : blocks_)
            std::free(b.first);
    }
    Snapshot<N> snapshot() const
    {
        std::lock_guard<std::mutex> lock(mutex_);
        return s_;
    }
    void reset_peaks()
    {
        std::lock_guard<std::mutex> lock(mutex_);
        s_.peak = s_.current;
        for (auto &r : s_.rows)
            r.peak = r.total();
    }
    void *allocate(size_t owner, size_t n, size_t alignment = alignof(std::max_align_t))
    {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto cap = s_.limit ? s_.limit : ceiling;
            if (owner >= N || !n || !alignment || (alignment & (alignment - 1)) || s_.current > cap ||
                s_.pending > cap - s_.current || n > cap - s_.current - s_.pending)
            {
                failed(owner);
                return nullptr;
            }
            s_.pending += n;
        }
        void *p = nullptr;
        if (posix_memalign(&p, std::max(alignment, sizeof(void *)), n) != 0)
            p = nullptr;
        std::lock_guard<std::mutex> lock(mutex_);
        s_.pending -= n;
        if (p)
        {
            try
            {
                blocks_.emplace(p, Block{owner, n});
            }
            catch (...)
            {
                std::free(p);
                p = nullptr;
            }
        }
        if (!p)
        {
            failed(owner);
            return nullptr;
        }
        auto &r = s_.rows[owner];
        r.live += n;
        add(r, n);
        return p;
    }
    void *zero(size_t owner, size_t count, size_t size)
    {
        if (!size || count > std::numeric_limits<size_t>::max() / size)
        {
            std::lock_guard<std::mutex> lock(mutex_);
            failed(owner);
            return nullptr;
        }
        auto p = allocate(owner, count * size);
        if (p)
            std::memset(p, 0, count * size);
        return p;
    }
    // A mismatched owner is diagnosed; debit the original owner.
    bool release(void *p, size_t owner)
    {
        if (!p)
            return true;
        std::lock_guard<std::mutex> lock(mutex_);
        auto i = blocks_.find(p);
        if (i == blocks_.end())
        {
            ++s_.bad_events;
            return false;
        }
        auto b = i->second;
        if (b.owner != owner)
            ++s_.bad_events;
        auto &r = s_.rows[b.owner];
        std::free(p);
        blocks_.erase(i);
        r.live -= b.bytes;
        s_.current -= b.bytes;
        ++r.frees;
        return true;
    }
    // External allocations have already happened. Never pretend they were denied.
    bool external(size_t owner, Bytes n, bool increase)
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (owner >= N || !n)
        {
            ++s_.bad_events;
            return false;
        }
        auto &r = s_.rows[owner];
        if (increase)
        {
            if (n > ceiling - s_.current - s_.pending)
            {
                ++s_.bad_events;
                return false;
            }
            r.external += n;
            add(r, n);
        }
        else
        {
            if (n > r.external)
            {
                ++s_.bad_events;
                return false;
            }
            r.external -= n;
            s_.current -= n;
            ++r.frees;
        }
        return true;
    }
};
} // namespace metering
