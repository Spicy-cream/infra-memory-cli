// Linux linker injection confined to this executable; the production API is unchanged.
#include "memory.hpp"
#include <atomic>
#include <thread>
namespace
{
thread_local bool fail_next = false;
std::atomic<bool> entered{false}, proceed{false};
} // namespace
extern "C" void *__real_malloc(size_t);
extern "C" void *__wrap_malloc(size_t n)
{
    if (!fail_next)
        return __real_malloc(n);
    fail_next = false;
    entered.store(true);
    while (!proceed.load())
        std::this_thread::yield();
    return nullptr;
}
int main()
{
    metering::Ledger<2> m(4096, {4096, 0});
    std::thread blocked([&] {
        fail_next = true;
        if (m.allocate(0, 4096))
            std::abort();
    });
    while (!entered.load())
        std::this_thread::yield();
    auto s = m.snapshot();
    if (s.rows[0].pending != 4096 || s.current || s.pending != 4096 || m.allocate(1, 1))
        std::abort();
    if (!m.external(1, 32, true) || m.external(0, UINT64_MAX, true))
        std::abort();
    proceed = true;
    blocked.join();
    s = m.snapshot();
    if (s.rows[0].pending || s.current != 32 || s.pending || s.rows[0].failures != 1 || s.rows[1].failures != 1)
        return 1;
    if (!m.external(1, 32, false))
        return 2;
    auto p = m.allocate(0, 4096);
    return !p || !m.release(p, 0) || m.snapshot().current != 0;
}
