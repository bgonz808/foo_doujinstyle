#pragma once
// Our menu entries' names, and recognising them by label as Windows shows them (UTF-8), so the site icon goes beside
// ours and nothing else.
#include <string>
#include <string_view>
#include <vector>

namespace doujin::menu_label {

inline constexpr std::string_view submenu = "DoujinStyle";
inline constexpr std::string_view build_seek_index = "Build seek index";
inline constexpr std::string_view open_release = "Open release";
inline constexpr std::string_view repair_metadata = "Repair metadata";
inline constexpr std::string_view search = "Search DoujinStyle\xe2\x80\xa6";
inline constexpr std::string_view add_random = "Add random DoujinStyle releases";
inline constexpr std::string_view add_latest = "Add latest DoujinStyle additions";
inline constexpr std::string_view add_random_indexed = "Add a random indexed DoujinStyle release";

// The label as shown: no accelerator marks ("&&" is a literal '&'), nothing after a tab (a shortcut).
inline std::string shown(std::string_view label) {
    std::string out;
    out.reserve(label.size());
    for (std::size_t at = 0; at < label.size() && label[at] != '\t'; ++at) {
        if (label[at] == '&') {
            if (at + 1 < label.size() && label[at + 1] == '&') {
                out += '&';
                ++at;
            }
            continue;
        }
        out += label[at];
    }
    return out;
}

// Our submenu: named DoujinStyle and holding at least one of our entries.
inline bool our_submenu(std::string_view label, const std::vector<std::string>& children) {
    if (shown(label) != submenu) return false;
    for (const auto& child : children) {
        const auto name = shown(child);
        if (name == build_seek_index || name == open_release || name == repair_metadata) return true;
    }
    return false;
}

inline bool our_command(std::string_view label) { return shown(label) == search; }

}  // namespace doujin::menu_label
