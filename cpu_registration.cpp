// Test-only device boundary. No hardware registrations or DMA.
#include <atomic>
#include <new>
#include <ute/mempool/pool/pool_space.h>
static std::atomic<bool> fail{false};
void fail_registration_once()
{
    fail = true;
}
struct urma_context
{
};
struct urma_target_seg
{
};
urma_context_t *cpu_context()
{
    static urma_context_t context;
    return &context;
}
namespace UTE::detail
{
urma_target_seg_t *RegisterSegment(const MemPoolConfig &, uintptr_t) noexcept
{
    if (fail.exchange(false))
        return nullptr;
    return new (std::nothrow) urma_target_seg_t;
}
bool UnregisterSegment(urma_target_seg_t *segment) noexcept
{
    delete segment;
    return true;
}
} // namespace UTE::detail
