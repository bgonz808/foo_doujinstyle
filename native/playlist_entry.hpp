#pragma once
// A playlist entry that stands for something not indexed yet: our prefix, then the address it stands for, unchanged.
// The player asks this component about such a name before anything else and fetches nothing for it.
#include "site_links.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace doujin::entry {

inline constexpr std::string_view prefix = "foo_doujinstyle:";

inline std::string make(std::string_view address) { return std::string(prefix) + std::string(address); }

// The address an entry stands for; empty for anything that is not an entry.
inline std::string address(std::string_view path) {
    if (path.size() <= prefix.size()) return {};
    const auto same = std::equal(prefix.begin(), prefix.end(), path.begin(), [](char a, char b) {
        return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b);
    });
    return same ? std::string(path.substr(prefix.size())) : std::string{};
}

// What an entry stands for, when the component reads its address.
inline std::optional<discovery::SiteLink> read(std::string_view path) {
    const auto target = address(path);
    return target.empty() ? std::nullopt : discovery::read_link(target);
}

enum class State { waiting, indexing, retry };

// The mark at the start of an entry's row, in characters a text font draws in one colour.
inline std::string_view symbol(State state) {
    switch (state) {
    case State::waiting: return "\xE2\x97\x8C";   // U+25CC dotted circle
    case State::indexing: return "\xE2\x86\xBB";  // U+21BB clockwise open circle arrow
    case State::retry: return "\xE2\x9A\xA0";     // U+26A0 warning sign
    }
    return "?";
}

// The row's title: the mark, then the album; the address while nothing is known of it.
inline std::string title(State state, std::string_view album, std::string_view target) {
    std::string text(symbol(state));
    text += ' ';
    text += album.empty() ? target : album;
    for (auto& c : text)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return text;
}

// References of a release that was ready before its entry was on a playlist (the player adds what was dropped a
// little later): held for the entry's arrival, once, and only briefly, so that an entry brought back much later is
// left as it is.
template <class Reference>
class Awaited {
public:
    using Clock = std::chrono::steady_clock;
    static constexpr std::chrono::seconds held_for{30};

    void keep(std::int64_t release, std::vector<Reference> references, Clock::time_point now) {
        std::erase_if(held_, [&](const auto& item) { return now - item.second.since > held_for; });
        if (!references.empty()) held_[release] = {std::move(references), now};
    }
    std::optional<std::vector<Reference>> take(std::int64_t release, Clock::time_point now) {
        const auto found = held_.find(release);
        if (found == held_.end()) return {};
        auto held = std::move(found->second);
        held_.erase(found);
        if (now < held.since || now - held.since > held_for) return {};
        return std::move(held.references);
    }

private:
    struct Held {
        std::vector<Reference> references;
        Clock::time_point since;
    };
    std::map<std::int64_t, Held> held_;
};

}  // namespace doujin::entry
