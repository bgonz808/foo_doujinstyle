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

// After the prefix, on an entry that stands for a page and every page after it.
inline constexpr std::string_view onward_mark = "from:";

inline std::string make_onward(std::string_view address) {
    return std::string(prefix) + std::string(onward_mark) + std::string(address);
}

namespace detail {
// What follows our prefix; empty for anything that is not an entry.
inline std::string_view after_prefix(std::string_view path) {
    if (path.size() <= prefix.size()) return {};
    const auto same = std::equal(prefix.begin(), prefix.end(), path.begin(), [](char a, char b) {
        return a == (b >= 'A' && b <= 'Z' ? static_cast<char>(b - 'A' + 'a') : b);
    });
    return same ? path.substr(prefix.size()) : std::string_view{};
}
}  // namespace detail

// True for an entry that stands for a page and every page after it.
inline bool onward(std::string_view path) {
    const auto rest = detail::after_prefix(path);
    return rest.size() > onward_mark.size() && rest.starts_with(onward_mark);
}

// The address an entry stands for; empty for anything that is not an entry.
inline std::string address(std::string_view path) {
    auto rest = detail::after_prefix(path);
    if (rest.size() > onward_mark.size() && rest.starts_with(onward_mark)) rest.remove_prefix(onward_mark.size());
    return std::string(rest);
}

// What an entry stands for, when the component reads its address.
inline std::optional<discovery::SiteLink> read(std::string_view path) {
    const auto target = address(path);
    return target.empty() ? std::nullopt : discovery::read_link(target);
}

// The entries that follow a list address's first page: one per later page up to `limit`, then one for every page
// after those. With the number of pages unknown, one entry for all of them. Pages count from zero.
struct Pages {
    std::vector<std::string> pages;
    std::string onward;
};
inline Pages pages_after(const discovery::SiteLink& first, std::optional<std::int64_t> pages_in_all, int limit) {
    using Kind = discovery::SiteLink::Kind;
    Pages result;
    if (first.kind != Kind::search && first.kind != Kind::listing) return result;
    auto next = first;
    ++next.page;
    if (!pages_in_all) {
        result.onward = make_onward(discovery::link_url(next));
        return result;
    }
    for (int made = 0; made < limit && next.page < *pages_in_all; ++made, ++next.page)
        result.pages.push_back(make(discovery::link_url(next)));
    if (next.page < *pages_in_all) result.onward = make_onward(discovery::link_url(next));
    return result;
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

// The row's title for a page entry: which page, counted from one as the site shows it, and its address.
inline std::string page_title(const discovery::SiteLink& link, bool and_after, std::string_view target) {
    return std::string(symbol(State::waiting)) + (and_after ? " pages " : " page ") + std::to_string(link.page + 1) +
           (and_after ? " and after: " : ": ") + std::string(target);
}

class Gathered {
public:
    using Clock = std::chrono::steady_clock;
    using Tracks = std::vector<std::pair<std::int64_t, std::vector<std::string>>>;
    static constexpr std::chrono::milliseconds quiet{300};
    Tracks line(std::string_view, Clock::time_point) { return {}; }
    Tracks settled(Clock::time_point) { return {}; }
    Tracks all() { return {}; }
};

}  // namespace doujin::entry
