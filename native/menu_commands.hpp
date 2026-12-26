#pragma once
// What the menu's commands that add releases choose from.
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::menu_commands {

inline std::int64_t release_of_name(std::wstring_view) { return 0; }
inline std::vector<std::int64_t> releases(const std::vector<std::wstring>&) { return {}; }
inline std::optional<std::int64_t> drawn(const std::vector<std::int64_t>&, std::uint64_t) { return std::nullopt; }

}  // namespace doujin::menu_commands
