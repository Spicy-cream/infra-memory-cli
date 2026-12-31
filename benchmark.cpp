#include "memory.hpp"
#include <atomic>
#include <chrono>
#include <iostream>
#include <thread>
#include <vector>
using Clock = std::chrono::steady_clock;
int main()
{
    constexpr int iterations = 50000;
    std::cout << "workers,owners,round,pairs_per_sec,p99_sample_ns\n";
    for (int n : {1, 4, 8})
        for (int owners : {1, 8})
        {
            if (n == 1 && owners > 1)
                continue;
            for (int run = 0; run < 6; ++run)
            {
#ifdef BENCH_MODULE_LIMITS
                std::array<metering::Bytes, 8> caps{};
                caps.fill(65536);
                metering::Ledger<8> m(1 << 20, caps);
#else
                metering::Ledger<8> m(1 << 20);
#endif
                std::atomic<int> ready{0};
                std::atomic<bool> go{false};
                std::vector<std::thread> workers;
                std::vector<std::vector<long long>> samples(n);
                for (int i = 0; i < n; ++i)
                    workers.emplace_back([&, i] {
                        auto &v = samples[i];
                        v.reserve(iterations / 64 + 1);
                        size_t owner = i % owners;
                        ++ready;
                        while (!go.load())
                            std::this_thread::yield();
                        for (int j = 0; j < iterations; ++j)
                        {
                            bool sample = (j % 64) == 0;
                            auto t = sample ? Clock::now() : Clock::time_point{};
                            auto p = m.allocate(owner, 256);
                            if (!p || !m.release(p, owner))
                                std::abort();
                            if (sample)
                                v.push_back(
                                    std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - t).count());
                        }
                    });
                while (ready.load() != n)
                    std::this_thread::yield();
                auto begin = Clock::now();
                go = true;
                for (auto &t : workers)
                    t.join();
                auto elapsed = std::chrono::duration<double>(Clock::now() - begin).count();
                if (m.snapshot().current || m.snapshot().pending)
                    std::abort();
                std::vector<long long> all;
                for (auto &v : samples)
                    all.insert(all.end(), v.begin(), v.end());
                std::sort(all.begin(), all.end());
                if (run)
                    std::cout << n << "," << std::min(n, owners) << "," << run << ","
                              << static_cast<long long>(n * iterations / elapsed) << "," << all[all.size() * 99 / 100]
                              << "\n";
            }
        }
}
