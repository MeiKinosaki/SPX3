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
        if (name.empty() || !guestAddress ||
            !memory_.IsMapped(guestAddress, 4, memory::Access::Read)) return false;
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

        std::vector<std::string> insertedExports;
        try {
            for (const auto& symbol : module.exports) {
                if (symbol.name.empty() || !symbol.address || exports_.find(symbol.name) != exports_.end())
                    continue;
                const auto inserted = exports_.emplace(symbol.name, symbol.address);
                if (inserted.second) insertedExports.push_back(symbol.name);
            }
            modules_.emplace(key, module);
            moduleExportNames_.emplace(key, std::move(insertedExports));
        } catch (...) {
            const auto inserted = moduleExportNames_.find(key);
            if (inserted != moduleExportNames_.end()) {
                for (const auto& name : inserted->second) exports_.erase(name);
                moduleExportNames_.erase(inserted);
            } else {
                for (const auto& name : insertedExports) exports_.erase(name);
            }
            modules_.erase(key);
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
        auto module = it->second;
        if (!UnloadPpuPrx(memory_, module)) return false;
        const auto names = moduleExportNames_.find(key);
        if (names != moduleExportNames_.end()) {
            for (const auto& name : names->second) exports_.erase(name);
            moduleExportNames_.erase(names);
        }
        modules_.erase(it);
        return true;
    }

    void UnloadAll() noexcept {
        for (auto& item : modules_) {
            auto module = item.second;
            UnloadPpuPrx(memory_, module);
        }
        modules_.clear();
        moduleExportNames_.clear();
        exports_.clear();
    }

    const PrxModule* Find(const std::filesystem::path& path) const noexcept {
        const auto it = modules_.find(Normalize(path));
        return it == modules_.end() ? nullptr : &it->second;
    }
    std::size_t ModuleCount() const noexcept { return modules_.size(); }
    std::size_t ExportCount() const noexcept { return exports_.size(); }
    bool Resolve(const std::string& name, std::uint64_t& address) const noexcept {
        const auto firmware = firmwareExports_.find(name);
        if (firmware != firmwareExports_.end()) {
            address = firmware->second;
            return memory_.IsMapped(address, 4, memory::Access::Read);
        }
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
    std::map<std::string, std::vector<std::string>> moduleExportNames_;
};

} // namespace spx3::loader
