#pragma once

#include <string>
#include <cwctype>

namespace spx3 {

enum class GameFileFormat { Unknown, Iso, Chd, Pkg };

inline GameFileFormat ClassifyGameFile(const std::wstring& path) {
    const std::size_t slash = path.find_last_of(L"\\\\/");
    const std::size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash) || dot + 1 >= path.size())
        return GameFileFormat::Unknown;
    std::wstring extension = path.substr(dot);
    for (wchar_t& ch : extension) ch = static_cast<wchar_t>(std::towlower(ch));
    if (extension == L".iso") return GameFileFormat::Iso;
    if (extension == L".chd") return GameFileFormat::Chd;
    if (extension == L".pkg") return GameFileFormat::Pkg;
    return GameFileFormat::Unknown;
}

} // namespace spx3
