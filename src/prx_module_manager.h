#pragma once
#include "prx_loader.h"
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace spx3::loader {

struct PrxExport {
    std::string name;
    std::uint64_t address = 0;
    std::uint8_t binding = 0;
};

class PrxModuleManager {
public:
    explicit PrxModuleManager(memory::AddressSpace& memory) noexcept : memory_(memory) {}

    bool RegisterFirmwareExport(std::string name, std::uint64_t guestAddress) {
        if (name.empty() || !guestAddress) return false;
        firmwareExports_[std::move(name)] = guestAddress;
        return true;
    }

    PrxLoadResult Load(const std::filesystem::path& path) {
        const auto key = Normalize(path);
        const auto existing = modules_.find(key);
        if (existing != modules_.end()) {
            PrxLoadResult result;
            result.status = PrxLoadStatus::Loaded;
            result.module = existing->second;
            result.detail = "Module is already loaded.";
            return result;
        }

        PrxModule module;
        const auto resolver = [this](const std::string& name, std::uint64_t& address) {
            const auto firmware = firmwareExports_.find(name);
            if (firmware != firmwareExports_.end()) {
                address = firmware->second;
                return true;
            }
            const auto symbol = exports_.find(name);
            if (symbol == exports_.end()) return false;
            address = symbol->second;
            return true;
        };
        auto result = LoadPpuPrx(path, memory_, module, resolver);
        if (result.status != PrxLoadStatus::Loaded) return result;

        try {
            for (const auto& symbol : module.exports) {
                if (symbol.name.empty() || !symbol.address) continue;
                exports_[symbol.name] = symbol.address;
            }
            modules_.emplace(key, module);
        } catch (...) {
            for (const auto& symbol : module.exports) {
                const auto it = exports_.find(symbol.name);
                if (it != exports_.end() && it->second == symbol.address) exports_.erase(it);
            }
            memory_.Free(module.allocationBase);
            result.status = PrxLoadStatus::AddressSpaceExhausted;
            result.detail = "Host memory allocation failed while registering PRX module exports.";
            return result;
        }
        result.module = module;
        return result;
    }

    bool Unload(const std::filesystem::path& path) noexcept {
        const auto key = Normalize(path);
        const auto it = modules_.find(key);
        if (it == modules_.end()) return false;
        for (const auto& symbol : it->second.exports) {
            const auto exported = exports_.find(symbol.name);
            if (exported != exports_.end() && exported->second == symbol.address)
                exports_.erase(exported);
        }
        auto module = it->second;
        if (!UnloadPpuPrx(memory_, module)) return false;
        modules_.erase(it);
        return true;
    }

    const PrxModule* Find(const std::filesystem::path& path) const noexcept {
        const auto it = modules_.find(Normalize(path));
        return it == modules_.end() ? nullptr : &it->second;
    }
    std::size_t ModuleCount() const noexcept { return modules_.size(); }
    std::size_t ExportCount() const noexcept { return exports_.size(); }
    bool Resolve(const std::string& name, std::uint64_t& address) const noexcept {
        const auto firmware = firmwareExports_.find(name);
        if (firmware != firmwareExports_.end()) { address = firmware->second; return true; }
        const auto symbol = exports_.find(name);
        if (symbol == exports_.end()) return false;
        address = symbol->second;
        return true;
    }

private:
    static std::string Normalize(const std::filesystem::path& path) {
        auto value = path.lexically_normal().u8string();
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
        return value;
    }

    memory::AddressSpace& memory_;
    std::map<std::string, PrxModule> modules_;
    std::map<std::string, std::uint64_t> firmwareExports_;
    std::map<std::string, std::uint64_t> exports_;
};

} // namespace spx3::loader
