#include "bridge.hpp"
#include <iostream>
int main(int argc, char **argv)
{
    using namespace metering;
    if (argc != 2)
        return 1;
    cli::Runtime runtime;
    auto id = runtime.Start({argv[1], "memory"});
    auto service = std::make_shared<Service>(4096);
    auto reg = install(runtime, id, service);
    if (!reg)
        return 2;
    auto owner = Id::kInfraCli;
    auto p = service->Calloc(4, 64, owner);
    service->RecordExternalAlloc(owner, 32);
    if (!p || service->QueryAll().total_current_bytes != 288 || service->QueryModule(owner).current_bytes != 288)
        return 3;
    UTE::MemPoolStats simulated{};
    simulated.chargedBytes = 8192;
    service->sample(simulated);
    service->sample(simulated);
    std::cout << id << std::endl;
    std::string line;
    std::getline(std::cin, line);
    if (!cli::commands::UnregisterCommands(runtime, reg))
        return 4;
    service->RecordExternalFree(owner, 32);
    service->Free(p, owner);
    runtime.Stop(id);
    return service->QueryAll().total_current_bytes ? 5 : 0;
}
