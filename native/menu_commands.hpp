#pragma once
// What the menu's commands that add releases choose from.
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::menu_commands {

// The release a published track file is of, from its name ("<release>-…"); 0 for a name of another shape.
inline std::int64_t release_of_name(std::wstring_view name) {
    std::int64_t release = 0;
    std::size_t at = 0;
    for (; at < name.size() && name[at] >= L'0' && name[at] <= L'9' && at < 18; ++at) release = release * 10 + (name[at] - L'0');
    return at && at < name.size() && name[at] == L'-' ? release : 0;
}

// The releases those files are of, each once, in ascending order.
inline std::vector<std::int64_t> releases(const std::vector<std::wstring>& names) {
    std::vector<std::int64_t> found;
    for (const auto& name : names)
        if (const auto release = release_of_name(name)) found.push_back(release);
    std::ranges::sort(found);
    found.erase(std::unique(found.begin(), found.end()), found.end());
    return found;
}

// One of them by a draw; none of none.
inline std::optional<std::int64_t> drawn(const std::vector<std::int64_t>& of, std::uint64_t draw) {
    if (of.empty()) return std::nullopt;
    return of[draw % of.size()];
}

}  // namespace doujin::menu_commands
