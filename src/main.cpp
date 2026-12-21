#include <iostream>
#include <string_view>
#include "platform_target.h"
#include "memory_budget.h"

int main(int argc, char** argv) {
    using namespace spx3;
    if (argc > 1 && std::string_view(argv[1]) == "--version") {
        std::cout << "SPX3 0.9b\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--platform") {
        std::cout << "OS: " << platform::OperatingSystemName(platform::kOperatingSystem) << '\n';
        std::cout << "CPU: " << platform::CpuArchitectureName(platform::kCpuArchitecture) << '\n';
        std::cout << "AVX baseline required: no\n";
        std::cout << "Tracked memory policy: " << (memory::kDefaultWorkingSetBudgetBytes / (1024U * 1024U)) << " MiB\n";
        return 0;
    }
    if (argc > 1 && std::string_view(argv[1]) == "--help") {
        std::cout << "SPX3 experimental PS3 emulator\n"
                     "Usage: spx3 [--help|--version|--platform]\n";
        return 0;
    }
    std::cout << "SPX3 - PlayStation 3 emulator project\n";
    std::cout << "Target: " << platform::OperatingSystemName(platform::kOperatingSystem)
              << " / " << platform::CpuArchitectureName(platform::kCpuArchitecture) << '\n';
    std::cout << "Status: development build; commercial game execution is not yet validated.\n";
    return 0;
}
