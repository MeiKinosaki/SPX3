#pragma once

#include <string>
#include <cwctype>

namespace spx3 {

enum class GameFileFormat { Unknown, Folder, Elf, Self, Iso, Chd, Pkg };

inline GameFileFormat ClassifyGameFile(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\\\/");
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) || dot + 1 >= path.size())
        return GameFileFormat::Unknown;
    std::wstring extension = path.substr(dot);
    for (wchar_t& ch : extension) ch = static_cast<wchar_t>(std::towlower(ch));
    if (extension == L".elf") return GameFileFormat::Elf;
    if (extension == L".self") return GameFileFormat::Self;
    if (extension == L".iso") return GameFileFormat::Iso;
    if (extension == L".chd") return GameFileFormat::Chd;
    if (extension == L".pkg") return GameFileFormat::Pkg;
    return GameFileFormat::Unknown;
}

// Recognizes the common extracted-game folder roots without claiming that all
// folder layouts or encrypted EBOOT.BIN files are loadable.
inline GameFileFormat ClassifyGamePath(const std::wstring& path) {
    std::wstring normalized = path;
    for (wchar_t& ch : normalized) {
        if (ch == L'/') ch = L'\\\\';
        ch = static_cast<wchar_t>(std::towupper(ch));
    }
    while (normalized.size() > 3U && normalized.back() == L'\\\\') normalized.pop_back();
    const auto endsWith = [&normalized](const std::wstring& suffix) {
        return normalized.size() >= suffix.size() &&
            normalized.compare(normalized.size() - suffix.size(), suffix.size(), suffix) == 0;
    };
    if (endsWith(L"\\\\PS3_GAME") || endsWith(L"\\\\PS3_GAME\\\\USRDIR") ||
        endsWith(L"\\\\USRDIR\\\\EBOOT.BIN") ||
        endsWith(L"\\\\USRDIR\\\\EBOOT.ELF")) return GameFileFormat::Folder;
    return ClassifyGameFile(path);
}

} // namespace spx3
