// Measure retained sets and cross-thread return, independent of host libraries.
#include "memory.hpp"
#include <chrono>
#include <iostream>
#include <random>
#include <thread>
#include <vector>
using Clock = std::chrono::steady_clock;
int main()
{
    constexpr size_t blocks = 40000;
    std::cout << "workers,owners,round,pairs_per_sec,p99_sample_ns\n";
    for (int owners : {1, 8})
        for (int round = 0; round < 6; round++)
        {
            metering::Ledger<8> ledger(32ULL << 20);
            std::vector<std::pair<void *, size_t>> live(blocks);
            std::vector<int64_t> samples(((blocks + 127) / 128) * 8);
            std::mt19937 rng(42);
            auto begin = Clock::now();
            for (size_t i = 0; i < blocks; i++)
            {
                auto owner = i % owners;
                auto p = ledger.allocate(owner, 256);
                if (!p)
                    std::abort();
                live[i] = {p, owner};
            }
            auto before = Clock::now();
            std::shuffle(live.begin(), live.end(), rng);
            auto after = Clock::now();
            std::vector<std::thread> threads;
            for (int w = 0; w < 8; w++)
                threads.emplace_back([&, w] {
                    for (size_t i = w; i < blocks; i += 8)
                    {
                        auto sample = i / 8 % 16 == 0;
                        auto start = sample ? Clock::now() : Clock::time_point{};
                        if (!ledger.release(live[i].first, live[i].second))
                            std::abort();
                        if (sample)
                            samples[(i / 128) * 8 + w] =
                                std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count();
                    }
                });
            for (auto &t : threads)
                t.join();
            double elapsed = std::chrono::duration<double>(before - begin + (Clock::now() - after)).count();
            if (ledger.snapshot().current)
                std::abort();
            std::sort(samples.begin(), samples.end());
            if (round)
                std::cout << "8," << owners << "," << round << "," << static_cast<long long>(blocks / elapsed) << ","
                          << samples[samples.size() * 99 / 100] << "\n";
        }
}
