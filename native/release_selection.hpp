#pragma once

// What a playlist selection of DoujinStyle tracks resolves to for the context menu.
#include <algorithm>
#include <string>
#include <vector>

namespace doujin {

// The release every item names; empty when they differ, one names none, or there are none.
inline std::string common_release(const std::vector<std::string>& releases) {
    if (releases.empty() || releases.front().empty()) return {};
    for (const auto& release : releases)
        if (release != releases.front()) return {};
    return releases.front();
}

struct MemberKey {
    std::string archive;  // the hoster link
    std::string member;
    bool operator==(const MemberKey&) const = default;
};

// Each archive member once, in selection order.
inline std::vector<MemberKey> distinct_members(const std::vector<MemberKey>& selected) {
    std::vector<MemberKey> members;
    for (const auto& key : selected)
        if (std::find(members.begin(), members.end(), key) == members.end()) members.push_back(key);
    return members;
}

}  // namespace doujin
