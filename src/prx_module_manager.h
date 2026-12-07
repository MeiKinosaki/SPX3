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

    struct DirectoryLoadSummary {
        std::size_t discovered = 0;
        std::size_t loaded = 0;
        std::size_t unresolved = 0;
        std::size_t rejected = 0;
        std::vector<std::string> details;
    };

    // Load a firmware/game module directory in dependency-friendly passes.
    // A module that initially has unresolved imports is retried after other
    // modules have published their exports. Encrypted SELF/SPR​X containers
    // remain rejected by LoadPpuPrx; this routine does not bypass encryption.
    DirectoryLoadSummary LoadDirectory(const std::filesystem::path& directory,
                                       bool recursive = true) {
        DirectoryLoadSummary summary;
        std::error_code ec;
        if (!std::filesystem::is_directory(directory, ec) || ec) {
            summary.rejected = 1;
            summary.details.push_back("Module search path is not a readable directory.");
            return summary;
        }
        std::vector<std::filesystem::path> candidates;
        const auto accept = [](const std::filesystem::path& file) {
            auto extension = file.extension().u8string();
            std::transform(extension.begin(), extension.end(), extension.begin(),
                [](unsigned char c) { return static_cast<char>(
                    c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
            return extension == ".sprx" || extension == ".prx" || extension == ".elf";
        };
        try {
            if (recursive) {
                for (std::filesystem::recursive_directory_iterator it(
                         directory, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     it != end; it.increment(ec)) {
                    if (ec) { ec.clear(); continue; }
                    if (it->is_regular_file(ec) && !ec && accept(it->path()))
                        candidates.push_back(it->path());
                    ec.clear();
                }
            } else {
                for (std::filesystem::directory_iterator it(
                         directory, std::filesystem::directory_options::skip_permission_denied, ec), end;
                     it != end; it.increment(ec)) {
                    if (ec) { ec.clear(); continue; }
                    if (it->is_regular_file(ec) && !ec && accept(it->path()))
                        candidates.push_back(it->path());
                    ec.clear();
                }
            }
            std::sort(candidates.begin(), candidates.end());
        } catch (...) {
            summary.rejected = 1;
            summary.details.push_back("Host filesystem enumeration failed.");
            return summary;
        }
        summary.discovered = candidates.size();
        std::vector<std::filesystem::path> pending;
        pending.reserve(candidates.size());
        for (const auto& candidate : candidates) {
            if (Find(candidate)) continue;
            pending.push_back(candidate);
        }
        // Revisit unresolved modules after each pass: dependencies later in
        // lexical order can now satisfy imports of modules encountered earlier.
        bool madeProgress = true;
        while (!pending.empty() && madeProgress) {
            madeProgress = false;
            std::vector<std::filesystem::path> next;
            next.reserve(pending.size());
            for (const auto& candidate : pending) {
                auto loaded = Load(candidate);
                if (loaded.status == PrxLoadStatus::Loaded) {
                    ++summary.loaded;
                    madeProgress = true;
                } else if (loaded.status == PrxLoadStatus::UnresolvedImport) {
                    next.push_back(candidate);
                } else {
                    ++summary.rejected;
                    if (summary.details.size() < 64)
                        summary.details.push_back(candidate.filename().u8string() + ": " + loaded.detail);
                }
            }
            pending = std::move(next);
        }
        summary.unresolved = pending.size();
        for (const auto& candidate : pending) {
            if (summary.details.size() >= 64) break;
            summary.details.push_back(candidate.filename().u8string() +
                ": imports remain unresolved after loading available modules.");
        }
        return summary;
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
