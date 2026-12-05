#pragma once

// Paths as the preferences page shows and stores them (owner decisions 2026-12-04): the most
// specific of a few well-known folders (%LOCALAPPDATA%, %APPDATA%, %USERPROFILE%) is shown by name
// in place of the folder - shorter, and the user name stays off the screen; %VARS% the user types
// are expanded; the default location is stored as empty, so it follows the profile wherever
// foobar2000 runs. Windows path rules (letter case and separator style do not matter), written
// portably: the page supplies the known folders and the variable lookup.
#include <algorithm>
#include <cstddef>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>

namespace doujin::paths {

struct Known {
    std::wstring name;    // e.g. L"APPDATA"
    std::wstring folder;  // what it names, e.g. L"C:\\Users\\me\\AppData\\Roaming"
};

namespace detail {
inline wchar_t fold(wchar_t c) {
    if (c == L'/') return L'\\';
    return c >= L'A' && c <= L'Z' ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}
inline std::wstring_view trimmed(std::wstring_view path) {
    while (path.size() > 1 && (path.back() == L'\\' || path.back() == L'/')) path.remove_suffix(1);
    return path;
}
// `path` starts with `folder` on a whole component: the length matched, or none.
inline std::optional<std::size_t> under(std::wstring_view path, std::wstring_view folder) {
    folder = trimmed(folder);
    if (folder.empty() || path.size() < folder.size()) return std::nullopt;
    for (std::size_t i = 0; i < folder.size(); ++i)
        if (fold(path[i]) != fold(folder[i])) return std::nullopt;
    if (path.size() > folder.size() && fold(path[folder.size()]) != L'\\') return std::nullopt;
    return folder.size();
}
}  // namespace detail

// The same location: letter case, separator style and trailing separators ignored.
inline bool same_path(std::wstring_view a, std::wstring_view b) {
    a = detail::trimmed(a);
    b = detail::trimmed(b);
    if (a.empty() || a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (detail::fold(a[i]) != detail::fold(b[i])) return false;
    return true;
}

// For display: `path` with the most specific known folder that contains it written as %NAME%; the
// path unchanged when none does.
inline std::wstring shorthand(std::wstring_view path, std::span<const Known> known) {
    const Known* best = nullptr;
    std::size_t length = 0;
    for (const auto& folder : known)
        if (const auto matched = detail::under(path, folder.folder); matched && *matched > length) {
            best = &folder;
            length = *matched;
        }
    if (!best) return std::wstring(path);
    std::wstring shown = L"%" + best->name + L"%";
    for (auto rest = path.substr(length); const auto c : rest) shown += c == L'/' ? L'\\' : c;
    return shown;
}

// Typed text: each %NAME% the lookup knows is replaced by its value; anything else stays as typed.
inline std::wstring expand(std::wstring_view text,
                           const std::function<std::optional<std::wstring>(std::wstring_view)>& lookup) {
    std::wstring out;
    std::size_t at = 0;
    while (at < text.size()) {
        const auto open = text.find(L'%', at);
        if (open == std::wstring_view::npos) break;
        const auto close = text.find(L'%', open + 1);
        if (close == std::wstring_view::npos) break;
        const auto name = text.substr(open + 1, close - open - 1);
        const auto value = name.empty() ? std::nullopt : lookup(name);
        out.append(text.substr(at, open - at));
        if (value) {
            out += *value;
            at = close + 1;
        } else {
            out += L'%';  // not a variable: keep it, and let the closing % start the next look
            at = open + 1;
        }
    }
    out.append(text.substr(std::min(at, text.size())));
    return out;
}

// What the setting stores: empty for the default location (it then follows the profile), else the path.
inline std::wstring stored(std::wstring_view path, std::wstring_view default_path) {
    return same_path(path, default_path) ? std::wstring{} : std::wstring(path);
}
}  // namespace doujin::paths
