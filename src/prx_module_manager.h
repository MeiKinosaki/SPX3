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
        std::vector<std::string> dependencies;
        const auto resolver = [this, &dependencies](const std::string& name, std::uint64_t& address) {
            try {
                const auto firmware = firmwareExports_.find(name);
                if (firmware != firmwareExports_.end()) {
                    address = firmware->second;
                    return true;
                }
                std::string provider;
                if (!ResolveModuleExport(name, address, &provider)) return false;
                if (!provider.empty() &&
                    std::find(dependencies.begin(), dependencies.end(), provider) == dependencies.end())
                    dependencies.push_back(std::move(provider));
                return true;
            } catch (...) {
                // Treat host allocation failure as an unresolved import. The
                // PRX loader then rolls back its guest allocation instead of
                // allowing an exception to escape with partially mapped code.
                return false;
            }
        };
        auto result = LoadPpuPrx(path, memory_, module, resolver);
        if (result.status != PrxLoadStatus::Loaded) return result;

        try {
            for (const auto& symbol : module.exports) {
                if (symbol.name.empty() || !symbol.address) continue;
                exports_[symbol.name].push_back({key, symbol.address, symbol.binding});
            }
            modules_.emplace(key, module);
            dependencies_[key] = std::move(dependencies);
        } catch (...) {
            RemoveExportsForOwner(key);
            dependencies_.erase(key);
            modules_.erase(key);
            memory_.Free(module.allocationBase);
            result.status = PrxLoadStatus::AddressSpaceExhausted;
            result.detail = "Host memory allocation failed while registering PRX module exports.";
            return result;
        }
        result.module = module;
        return result;
    }

    bool Unload(const std::filesystem::path& path) {
        const auto key = Normalize(path);
        const auto it = modules_.find(key);
        if (it == modules_.end()) return false;
        // A provider cannot be unmapped while any loaded consumer references it.
        for (const auto& item : dependencies_) {
            if (item.first == key) continue;
            if (std::find(item.second.begin(), item.second.end(), key) != item.second.end())
                return false;
        }
        auto module = it->second;
        if (!UnloadPpuPrx(memory_, module)) return false;
        RemoveExportsForOwner(key);
        dependencies_.erase(key);
        modules_.erase(it);
        return true;
    }

    void UnloadAll() noexcept {
        // Unload consumers before providers. A provider remains mapped while
        // any still-loaded consumer has relocations pointing into it.
        bool progress = true;
        while (!modules_.empty() && progress) {
            progress = false;
            for (auto it = modules_.begin(); it != modules_.end();) {
                const auto& key = it->first;
                bool hasDependents = false;
                for (const auto& dependency : dependencies_) {
                    if (dependency.first == key) continue;
                    if (std::find(dependency.second.begin(), dependency.second.end(), key) !=
                        dependency.second.end()) {
                        hasDependents = true;
                        break;
                    }
                }
                if (hasDependents || !UnloadPpuPrx(memory_, it->second)) {
                    ++it;
                    continue;
                }
                RemoveExportsForOwner(key);
                dependencies_.erase(key);
                it = modules_.erase(it);
                progress = true;
            }
        }
        // Cycles or guest-memory release failures retain their bookkeeping.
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

    const PrxModule* Find(const std::filesystem::path& path) const {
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
        if (!ResolveModuleExport(name, address)) return false;
        return memory_.IsMapped(address, 4, memory::Access::Read);
    }

private:
    struct OwnedExport {
        std::string owner;
        std::uint64_t address = 0;
        std::uint8_t binding = 0;
    };

    bool ResolveModuleExport(const std::string& name, std::uint64_t& address,
                             std::string* owner = nullptr) const {
        const auto symbol = exports_.find(name);
        if (symbol == exports_.end() || symbol->second.empty()) return false;
        // ELF STB_GLOBAL (1) precedes STB_WEAK (2); newest provider wins ties.
        for (auto it = symbol->second.rbegin(); it != symbol->second.rend(); ++it) {
            if (it->binding == 1 && it->address) {
                address = it->address;
                if (owner) *owner = it->owner;
                return true;
            }
        }
        for (auto it = symbol->second.rbegin(); it != symbol->second.rend(); ++it) {
            if (it->binding == 2 && it->address) {
                address = it->address;
                if (owner) *owner = it->owner;
                return true;
            }
        }
        return false;
    }

    void RemoveExportsForOwner(const std::string& owner) noexcept {
        for (auto it = exports_.begin(); it != exports_.end();) {
            auto& providers = it->second;
            providers.erase(std::remove_if(providers.begin(), providers.end(),
                [&owner](const OwnedExport& item) { return item.owner == owner; }),
                providers.end());
            if (providers.empty()) it = exports_.erase(it);
            else ++it;
        }
    }

    static std::string Normalize(const std::filesystem::path& path) {
        auto value = path.lexically_normal().u8string();
        std::transform(value.begin(), value.end(), value.begin(),
            [](unsigned char c) { return static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c); });
        return value;
    }

    memory::AddressSpace& memory_;
    std::map<std::string, PrxModule> modules_;
    std::map<std::string, std::uint64_t> firmwareExports_;
    std::map<std::string, std::vector<OwnedExport>> exports_;
    std::map<std::string, std::vector<std::string>> dependencies_;
};

} // namespace spx3::loader
