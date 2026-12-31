#pragma once
#include "memory.hpp"
#include <chrono>
namespace metering
{
// Informational gauges only. Never feed periodic samples to external().
struct PoolView
{
    Bytes charged{}, registered{}, peak_capacity{}, pins{}, quarantined_segments{}, reserved_va{}, small_live{},
        large_live{}, grow_errors{}, retire_errors{};
};
class PoolCache
{
    using Clock = std::chrono::steady_clock;
    mutable std::mutex mutex_;
    PoolView data_{};
    Clock::time_point at_{};
    bool valid_ = false;

  public:
    void publish(PoolView view)
    {
        std::lock_guard<std::mutex> l(mutex_);
        data_ = view;
        at_ = Clock::now();
        valid_ = true;
    }
    void invalidate()
    {
        std::lock_guard<std::mutex> l(mutex_);
        valid_ = false;
    }
    bool read(PoolView &out, Clock::duration ttl) const
    {
        std::lock_guard<std::mutex> l(mutex_);
        if (!valid_ || Clock::now() - at_ >= ttl)
            return false;
        out = data_;
        return true;
    }
};
} // namespace metering
