#include "memory.hpp"
#include <iostream>
#include <thread>
#include <vector>
#define CHECK(x)                                                                                                       \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(x))                                                                                                      \
        {                                                                                                              \
            std::cerr << "check failed at " << __LINE__ << std::endl;                                                  \
            std::abort();                                                                                              \
        }                                                                                                              \
    } while (false)
using namespace metering;
int main()
{
    using L = Ledger<3>;
    using U = L::Update;
    L m(256, {64, 256, 0});
    auto a = m.allocate(0, 64);
    CHECK(a && !m.allocate(0, 1));
    auto b = m.allocate(1, 192);
    CHECK(b && !m.allocate(1, 1));
    CHECK(m.release(a, 0) && m.release(b, 1));
    CHECK(m.report(0, 0, 1, 1, 16) == U::Applied);
    CHECK(m.report(0, 0, 1, 1, 16) == U::Duplicate);
    CHECK(m.report(0, 0, 1, 1, 17) == U::Conflict);
    CHECK(m.report(0, 1, 1, 1, 16) == U::Applied);
    CHECK(m.external(0, 16, true));
    CHECK(!m.external(0, 17, false));
    CHECK(m.external(0, 16, false));
    CHECK(m.module(0).tracked == 32);
    CHECK(m.report(0, 0, 1, 2, 0) == U::Applied);
    CHECK(m.report(0, 0, 1, 1, 16) == U::Stale);
    CHECK(m.report(0, 1, 2, 1, 80) == U::Applied);
    CHECK(m.report(0, 1, 1, 99, 0) == U::Stale);
    CHECK(!m.allocate(0, 1) && m.snapshot().current == 80);
    CHECK(m.report(0, 1, 2, 2, 0) == U::Applied);
    CHECK(m.report(0, 64, 1, 1, 1) == U::Invalid);
    CHECK(m.report(0, 0, 0, 1, 1) == U::Invalid);
    CHECK(m.report(0, 0, 1, 0, 1) == U::Invalid);
    CHECK(m.external(1, 1, true));
    CHECK(m.report(0, 0, 2, 1, UINT64_MAX) == U::Overflow);
    CHECK(m.external(1, 1, false));
    CHECK(m.report(0, 0, 2, 1, UINT64_MAX) == U::Applied);
    CHECK(m.report(0, 0, 2, 2, 0) == U::Applied);
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    std::vector<std::thread> threads;
    for (int i = 0; i < 16; i++)
        threads.emplace_back([&] {
            auto p = m.allocate(0, 16);
            ++ready;
            while (!go.load())
                std::this_thread::yield();
            if (p)
                CHECK(m.release(p, 0));
            for (int j = 1; j <= 1000; ++j)
                m.report(1, 3, 1, j, j);
        });
    while (ready.load() != 16)
        std::this_thread::yield();
    CHECK(m.snapshot().current == 64);
    go = true;
    for (auto &t : threads)
        t.join();
    CHECK(m.snapshot().current == 1000);
    CHECK(m.module(1).duplicates + m.module(1).stale == 15000);
    CHECK(m.report(1, 3, 1, 1001, 0) == U::Applied);
    CHECK(!m.snapshot().current && !m.snapshot().pending);
}
