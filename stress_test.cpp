#include "memory.hpp"
#include <atomic>
#include <iostream>
#include <thread>
#include <vector>
#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::cerr << "check at " << __LINE__ << ": " #x << std::endl;                                              \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (false)
using namespace metering;
int main()
{
    Ledger<8> m(65536);
    CHECK(!m.allocate(0, SIZE_MAX, 128));
    CHECK(!m.allocate(0, 128, 0));
    CHECK(!m.external(8, 1, true));
    CHECK(!m.external(1, 0, true));
    CHECK(m.release(nullptr, 0));
    auto p = static_cast<unsigned char *>(m.allocate(1, 31, 1));
    CHECK(p && !m.release(p + 1, 1));
    CHECK(m.module(1).live == 31);
    CHECK(m.release(p, 1));
    // Hold more allocations than there are buckets; free from other threads.
    std::vector<void *> ptr(32768);
    for (size_t i = 0; i < ptr.size(); ++i)
    {
        ptr[i] = m.allocate(i % 8, 2);
        CHECK(ptr[i]);
    }
    CHECK(!m.allocate(2, 1));
    CHECK(m.snapshot().peak == 65536);
    std::vector<std::thread> threads;
    for (size_t t = 0; t < 8; ++t)
        threads.emplace_back([&, t] {
            for (size_t i = t; i < ptr.size(); i += 8)
                CHECK(m.release(ptr[i], t));
        });
    for (auto &t : threads)
        t.join();
    threads.clear();
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::atomic<int> active{8};
    for (size_t i = 0; i < 8; ++i)
        threads.emplace_back([&, i] {
            ++ready;
            while (!go.load())
                std::this_thread::yield();
            for (int j = 0; j < 20000; ++j)
            {
                CHECK(m.external(i, 16, true));
                auto n = 1 + size_t(j % 1024);
                auto q = m.allocate(i, n, 64);
                CHECK(q && reinterpret_cast<uintptr_t>(q) % 64 == 0);
                std::memset(q, 1, n);
                CHECK(m.release(q, i));
                CHECK(m.external(i, 16, false));
            }
            --active;
        });
    while (ready.load() != 8)
        std::this_thread::yield();
    go = true;
    do
    {
        auto s = m.snapshot();
        Bytes sum = 0;
        for (auto &r : s.rows)
        {
            sum += r.total();
            CHECK(r.peak >= r.total());
        }
        CHECK(sum == s.current && s.current <= s.peak && s.current + s.pending <= s.limit);
        m.reset_peaks();
        std::this_thread::yield();
    } while (active.load());
    for (auto &t : threads)
        t.join();
    auto end = m.snapshot();
    CHECK(!end.pending && !end.current);
    for (auto &r : end.rows)
        CHECK(!r.external && !r.live && r.allocations == r.frees);
    // Exactly four requests can own a full 4 KiB budget in a synchronized race.
    Ledger<8> exact(4096);
    threads.clear();
    ready = 0;
    go = false;
    for (int i = 0; i < 8; i++)
        threads.emplace_back([&, i] {
            auto q = exact.allocate(i, 1024);
            ++ready;
            while (!go.load())
                std::this_thread::yield();
            if (q)
                CHECK(exact.release(q, i));
        });
    while (ready.load() != 8)
        std::this_thread::yield();
    CHECK(exact.snapshot().current == 4096);
    go = true;
    for (auto &t : threads)
        t.join();
    CHECK(exact.snapshot().current == 0);
}
