#include "pool.hpp"
#include <iostream>
#include <thread>
#include <vector>
#define CHECK(expr)                                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(expr))                                                                                                   \
        {                                                                                                              \
            std::cerr << __LINE__ << " failed: " #expr << std::endl;                                                   \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (false)
int main()
{
    using namespace metering;
    Ledger<3> m(128);
    CHECK(!m.allocate(3, 8));
    CHECK(!m.allocate(0, 0));
    CHECK(!m.allocate(0, 3, 7));
    CHECK(!m.zero(1, SIZE_MAX, 2));
    auto p = static_cast<unsigned char *>(m.zero(0, 16, 8));
    CHECK(p && std::all_of(p, p + 128, [](auto c) { return !c; }));
    CHECK(!m.allocate(1, 1));
    std::thread other([&] { CHECK(m.release(p, 1)); });
    other.join();
    CHECK(m.snapshot().bad_events == 2);
    CHECK(!m.release(&m, 0));
    CHECK(m.external(1, 160, true));
    CHECK(!m.allocate(1, 1));
    CHECK(!m.external(1, 161, false));
    CHECK(m.external(1, 160, false));
    CHECK(m.snapshot().peak == 160);
    m.reset_peaks();
    CHECK(m.snapshot().peak == 0);
    p = static_cast<unsigned char *>(m.allocate(1, 32, 4096));
    CHECK(p && reinterpret_cast<uintptr_t>(p) % 4096 == 0);
    CHECK(m.release(p, 1));
    CHECK(m.snapshot().current == 0);
    Ledger<2> big;
    CHECK(big.external(0, UINT64_MAX, true));
    CHECK(!big.external(0, 1, true));
    CHECK(big.external(0, UINT64_MAX, false));
    PoolCache cache;
    PoolView view;
    CHECK(!cache.read(view, std::chrono::seconds(1)));
    cache.publish({5, 4, 3, 2, 1});
    CHECK(cache.read(view, std::chrono::seconds(1)) && view.pins == 2);
    CHECK(!cache.read(view, std::chrono::seconds(0)));
    cache.invalidate();
    CHECK(!cache.read(view, std::chrono::seconds(1)));
    std::vector<std::thread> workers;
    for (int t = 0; t < 8; t++)
        workers.emplace_back([&, t] {
            for (int i = 0; i < 5000; i++)
            {
                auto b = m.allocate(t % 3, 32);
                auto s = m.snapshot();
                CHECK(s.current + s.pending <= 128);
                CHECK(s.current == s.rows[0].total() + s.rows[1].total() + s.rows[2].total());
                if (b)
                    CHECK(m.release(b, t % 3));
            }
        });
    for (auto &t : workers)
        t.join();
    auto s = m.snapshot();
    CHECK(!s.current && !s.pending && s.peak <= 128);
    for (auto &r : s.rows)
        CHECK(r.allocations == r.frees);
}
