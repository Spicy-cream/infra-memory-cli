#pragma once
// Optional, compiled against the host's own headers.
#include "pool.hpp"
#include <commands/cli_commands.h>
#include <infra/infra_allocator.h>
#include <mempool.h>

namespace metering
{
namespace host = ubs::infra;
namespace cli = ock::infra::cli;
using Id = host::ModuleId;
constexpr size_t count = static_cast<size_t>(Id::kModuleCount);
inline size_t index(Id id)
{
    return static_cast<size_t>(id);
}
class Service final : public host::IAllocator, public host::IMemoryStats
{
    std::mutex sampling_;
    static host::ModuleMemoryStats convert(Id id, const Row &r)
    {
        return {id, r.total(), r.peak, r.allocations, r.frees, r.failures};
    }

  public:
    Ledger<count> ledger;
    PoolCache pool;
    explicit Service(Bytes limit = 0) : ledger(limit)
    {
    }
    void *Alloc(size_t n, Id id, size_t a = alignof(std::max_align_t)) override
    {
        return ledger.allocate(index(id), n, a);
    }
    void *Calloc(size_t n, size_t size, Id id) override
    {
        return ledger.zero(index(id), n, size);
    }
    void Free(void *p, Id id) noexcept override
    {
        ledger.release(p, index(id));
    }
    host::ModuleMemoryStats QueryModule(Id id) const override
    {
        if (index(id) >= count)
            return {};
        return convert(id, ledger.module(index(id)));
    }
    host::GlobalMemoryStats QueryAll() const override
    {
        auto s = ledger.snapshot();
        host::GlobalMemoryStats all;
        all.total_current_bytes = s.current;
        all.total_peak_bytes = s.peak;
        all.hard_limit_bytes = s.limit;
        all.modules.reserve(count);
        for (size_t i = 0; i < count; ++i)
            all.modules.push_back(convert(static_cast<Id>(i), s.rows[i]));
        return all;
    }
    void RecordExternalAlloc(Id id, Bytes n) noexcept override
    {
        ledger.external(index(id), n, true);
    }
    void RecordExternalFree(Id id, Bytes n) noexcept override
    {
        ledger.external(index(id), n, false);
    }
    void ResetPeaks() noexcept override
    {
        ledger.reset_peaks();
    }
    // Host calls this from an existing sampling point. No device work in CLI callbacks.
    void sample(const UTE::MemPoolStats &s)
    {
        pool.publish({s.chargedBytes, s.registeredBytes, s.peakBytes, s.pinCount, s.quarantinedSegments,
                      s.reservedVaBytes, s.small.outstandingBlocks, s.large.outstandingBlocks, s.growFailures,
                      s.retireFailures});
    }
    bool refresh(const UTE::MemPool &p)
    {
        std::lock_guard<std::mutex> guard(sampling_);
        UTE::MemPoolStats s{};
        if (p.GetStats(s) != UTE::MEM_SUCCESS)
        {
            pool.invalidate();
            return false;
        }
        sample(s);
        return true;
    }
};
inline cli::Registration install(cli::Runtime &runtime, const std::string &id, std::shared_ptr<Service> service)
{
    if (!service)
        return {};
    return cli::commands::RegisterCommands(
        runtime, id, {[service] {
            return cli::CommandGroup{
                "memory.stats",
                "infra memory show",
                {cli::ReadOnly("summary", "Accounting totals in bytes",
                               [service](const cli::Query &, cli::CliWriter &out) {
                                   auto s = service->ledger.snapshot();
                                   out.Printf("current=%ju peak=%ju pending=%ju limit=%ju bad_events=%ju\n",
                                              uintmax_t(s.current), uintmax_t(s.peak), uintmax_t(s.pending),
                                              uintmax_t(s.limit), uintmax_t(s.bad_events));
                               }),
                 cli::ReadOnly("modules", "Bytes per owner",
                               [service](const cli::Query &, cli::CliWriter &out) {
                                   auto s = service->ledger.snapshot();
                                   for (size_t i = 0; i < count; ++i)
                                   {
                                       auto &r = s.rows[i];
                                       if (!out.Printf("%s live=%ju external=%ju peak=%ju failed=%ju\n",
                                                       host::ModuleIdToName(static_cast<Id>(i)), uintmax_t(r.live),
                                                       uintmax_t(r.external), uintmax_t(r.peak), uintmax_t(r.failures)))
                                           break;
                                   }
                               }),
                 cli::ReadOnly(
                     "pool", "Last sample, not added to totals", [service](const cli::Query &, cli::CliWriter &out) {
                         PoolView v;
                         if (!service->pool.read(v, std::chrono::seconds(5)))
                             return out.Error("STALE");
                         out.Printf("charged=%ju registered=%ju peak_capacity=%ju pins=%ju quarantined_segments=%ju "
                                    "reserved_va=%ju small_live=%ju large_live=%ju grow_errors=%ju retire_errors=%ju\n",
                                    uintmax_t(v.charged), uintmax_t(v.registered), uintmax_t(v.peak_capacity),
                                    uintmax_t(v.pins), uintmax_t(v.quarantined_segments), uintmax_t(v.reserved_va),
                                    uintmax_t(v.small_live), uintmax_t(v.large_live), uintmax_t(v.grow_errors),
                                    uintmax_t(v.retire_errors));
                     })}};
        }});
}
} // namespace metering
