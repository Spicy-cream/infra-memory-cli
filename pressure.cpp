#include "memory.hpp"
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>
using Clock = std::chrono::steady_clock;
constexpr size_t budget = 500 * 1024;
using Ledger = metering::Ledger<17>;

void check(bool ok)
{
    if (!ok)
    {
        std::cerr << "Budget or ownership invariant failed\n";
        std::abort();
    }
}

void run(int pct, int workers, bool transfer, int iterations, bool warm)
{
    size_t base = budget * pct / 100;
    size_t room = budget - base;
#ifdef CAPS
    std::array<metering::Bytes, 17> caps{};
    caps.fill(65536);
    caps[16] = budget;
    Ledger m(budget, caps);
#else
    Ledger m(budget);
#endif
    auto held = m.allocate(16, base);
    check(held && m.snapshot().current == base);
    // Leave the entire available budget with owner 0, then borrow it on 1.
    // Neither a false rejection nor an extra byte at capacity is legal.
    for (int owner : {0, 1})
    {
        auto p = m.allocate(owner, room);
        check(p && !m.allocate(2, 1) && m.snapshot().current == budget);
        check(m.release(p, owner));
    }
    check(!m.snapshot().pending && m.snapshot().current == base);
    m.reset_peaks();
    const size_t bytes = transfer ? room / workers : 256;
    std::vector<std::vector<long long>> times(workers, std::vector<long long>(iterations));
    std::vector<int> failures(workers);
    std::vector<std::thread> threads;
    std::atomic<int> ready{0};
    std::atomic<bool> go{false};
    for (int i = 0; i < workers; ++i)
        threads.emplace_back([&, i] {
            auto &samples = times[i];
            int missed = 0;
            ++ready;
            while (!go.load())
                std::this_thread::yield();
            for (int j = 0; j < iterations; ++j)
            {
                size_t owner = i + (transfer && (j & 1) ? 8 : 0);
                auto start = Clock::now();
                auto p = m.allocate(owner, bytes);
                if (!p)
                    ++missed;
                else
                    check(m.release(p, owner));
                samples[j] = std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
            }
            failures[i] = missed;
        });
    while (ready.load() != workers)
        std::this_thread::yield();
    auto start = Clock::now();
    go = true;
    for (auto &t : threads)
        t.join();
    double sec = std::chrono::duration<double>(Clock::now() - start).count();
    auto s = m.snapshot();
    check(s.current == base && !s.pending && !s.bad_events && s.peak <= budget && s.peak >= base + bytes);
    check(m.release(held, 16) && !m.snapshot().current && !m.snapshot().pending);
    std::vector<long long> all;
    int failed = 0;
    for (int i = 0; i < workers; ++i)
    {
        failed += failures[i];
        all.insert(all.end(), times[i].begin(), times[i].end());
    }
    std::sort(all.begin(), all.end());
    if (!warm || failed)
        std::cout << pct << "," << (transfer ? "transfer" : "steady") << "," << workers << "," << bytes << ","
                  << all.size() << "," << failed << "," << static_cast<long long>((all.size() - failed) / sec) << ","
                  << all[(all.size() * 99 - 1) / 100] << "," << s.peak << std::endl;
    check(!failed);
}
int main(int argc, char **argv)
{
    check(argc == 2);
    int n = std::stoi(argv[1]);
    for (int pct : {90, 95, 99})
        for (int scenario : {0, 1, 2})
        {
            int workers = scenario == 1 ? 1 : 8;
            run(pct, workers, scenario != 0, 1000, true);
            run(pct, workers, scenario != 0, n, false);
        }
}
