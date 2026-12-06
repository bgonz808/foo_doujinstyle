#pragma once

#include <windows.h>
#include <filesystem>
#include <vector>

namespace doujin {
inline std::filesystem::path foobar_zlib_path() {
    std::vector<wchar_t> executable(32768);
    const auto length = GetModuleFileNameW(nullptr, executable.data(), static_cast<DWORD>(executable.size()));
    if (!length || length >= executable.size()) return {};
    return std::filesystem::path(executable.data()).parent_path() / L"zlib1.dll";
}
}
