#include "memory.hpp"
#include <iostream>
#include <string_view>
// Deterministic local fixture. The optional bridge serves real host queries.
int main(int argc, char **argv)
{
    metering::Ledger<2> ledger(4096);
    auto p = ledger.allocate(0, 256);
    if (!p)
        return 1;
    auto s = ledger.snapshot();
    ledger.release(p, 0);
    std::string_view verb = argc == 2 ? argv[1] : "";
    if (verb == "summary")
    {
        std::cout << "demo current=" << s.current << " peak=" << s.peak << " limit=" << s.limit << "\n";
    }
    else if (verb == "modules")
    {
        for (size_t i = 0; i < s.rows.size(); ++i)
            std::cout << "demo owner=" << i << " live=" << s.rows[i].live << "\n";
    }
    else
    {
        std::cerr << "usage: memory_cli summary|modules\n";
        return 2;
    }
}
