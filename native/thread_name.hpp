#pragma once
// Thread attribution (owner-approved naming: foo_doujinstyle::<role>). SetThreadDescription is
// resolved dynamically, so hosts without it (pre-1607 Windows) and non-Windows builds no-op.
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#endif

namespace doujin::thread_name {

inline constexpr std::string_view prefix = "foo_doujinstyle::";

// Wide thread description for a short ASCII role ([a-z0-9-], 1..48 chars); empty if invalid.
inline std::wstring describe(std::string_view role) {
    if (role.empty() || role.size() > 48) return {};
    for (const char c : role)
        if (!((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-')) return {};
    std::wstring out(prefix.begin(), prefix.end());
    for (const char c : role) out.push_back(static_cast<wchar_t>(c));
    return out;
}

// Names the calling thread; best effort, never throws.
inline void set(std::string_view role) noexcept {
#ifdef _WIN32
    try {
        const auto name = describe(role);
        if (name.empty()) return;
        using Describe = HRESULT(WINAPI*)(HANDLE, PCWSTR);
        static const auto function = [] {
            const auto module = GetModuleHandleW(L"kernel32.dll");
            return module ? reinterpret_cast<Describe>(reinterpret_cast<void*>(
                                GetProcAddress(module, "SetThreadDescription"))) : nullptr;
        }();
        if (function) (void)function(GetCurrentThread(), name.c_str());
    } catch (...) {
    }
#else
    (void)describe(role);
#endif
}

}  // namespace doujin::thread_name
