#include "bridge.hpp"
#include <iostream>
extern urma_context_t *cpu_context();
extern void fail_registration_once();
int main(int argc, char **argv)
{
    using namespace metering;
    if (argc != 2)
        return 1;
    cli::Runtime runtime;
    auto id = runtime.Start({argv[1], "memory"});
    std::array<Bytes, count> limits{};
    limits[index(Id::kInfraCli)] = 4096;
    auto service = std::make_shared<Service>(4096, limits);
    auto reg = install(runtime, id, service);
    if (!reg)
        return 2;
    auto owner = Id::kInfraCli;
    auto p = service->Calloc(4, 64, owner);
    service->report(owner, 1, 1, 1, 32);
    service->report(owner, 1, 1, 1, 32);
    if (!p || service->QueryAll().total_current_bytes != 288 || service->QueryModule(owner).current_bytes != 288)
        return 3;
    auto &pool = UTE::MemPool::GetInstance();
    if (service->refresh(pool))
        return 6;
    UTE::MemPoolConfig cfg;
    cfg.ctx = cpu_context();
    cfg.ctxId = 1;
    cfg.maxBytes = 16ULL << 20;
    fail_registration_once();
    if (pool.Init(cfg) != UTE::MEM_ERR || service->refresh(pool))
        return 14;
    if (pool.Init(cfg) != UTE::MEM_SUCCESS)
        return 7;
    UTE::MemAllocRequest request;
    request.size = 128;
    UTE::MemBuffer block{};
    uint32_t n = 0;
    if (pool.Allocate(request, &block, n) != UTE::MEM_SUCCESS || n != 1)
        return 8;
    if (!service->refresh(pool) || !service->refresh(pool))
        return 9;
    if (service->QueryAll().total_current_bytes != 288)
        return 10;
    // The pool can be larger than the direct budget without consuming it.
    auto remaining = service->Alloc(4096 - 288, owner);
    if (!remaining || service->Alloc(1, owner))
        return 11;
    try
    {
        service->summary([](auto) { throw 1; });
        return 16;
    }
    catch (int)
    {
    }
    if (!service->summary([&](auto line) {
            if (line.find("current=4096 ") == std::string_view::npos || service->summary([](auto) {}))
                std::abort();
        }))
        return 15;
    std::cout << id << std::endl;
    std::string line;
    std::getline(std::cin, line);
    if (!cli::commands::UnregisterCommands(runtime, reg))
        return 4;
    service->Free(remaining, owner);
    service->report(owner, 1, 1, 2, 0);
    service->Free(p, owner);
    runtime.Stop(id);
    PoolView view;
    if (pool.Deallocate(block.addr) != UTE::MEM_SUCCESS || !service->refresh(pool) ||
        !service->pool.read(view, std::chrono::seconds(1)) || view.small_live)
        return 12;
    if (pool.UnInit() != UTE::MEM_SUCCESS || service->refresh(pool) ||
        service->pool.read(view, std::chrono::seconds(1)))
        return 13;
    return service->QueryAll().total_current_bytes ? 5 : 0;
}
