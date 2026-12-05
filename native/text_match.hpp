#pragma once

// Hand-written matchers for the worker's two former std::regex patterns (owner direction
// 2026-12-04: "we don't need regex"; MSVC's <regex> is large). test_hand_matchers.cpp checks them
// against those regexes over generated inputs.
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace doujin::text_match {
namespace detail {
inline char lower(char ch) { return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch; }

// `word` (lowercase ASCII) at `at`, ignoring ASCII case.
inline bool word_at(std::string_view s, std::size_t at, std::string_view word) {
    if (at > s.size() || s.size() - at < word.size()) return false;
    for (std::size_t i = 0; i < word.size(); ++i)
        if (lower(s[at + i]) != word[i]) return false;
    return true;
}

// A separator between an event's name and number: '-', ' ', or U+2010, U+2011, U+2013 (UTF-8).
inline std::size_t separator_at(std::string_view s, std::size_t at) {
    if (at >= s.size()) return 0;
    if (s[at] == '-' || s[at] == ' ') return 1;
    for (const std::string_view dash : {"\xe2\x80\x90", "\xe2\x80\x91", "\xe2\x80\x93"})
        if (s.substr(at, 3) == dash) return 3;
    return 0;
}

inline std::size_t digits_at(std::string_view s, std::size_t at, std::size_t most) {
    std::size_t n = 0;
    while (n < most && at + n < s.size() && s[at + n] >= '0' && s[at + n] <= '9') ++n;
    return n;
}

// Name, optional separator, then `fewest`..`most` digits (the separator is tried first, as a
// greedy optional group is, and dropped if the digits do not follow it). Length, or 0.
inline std::size_t numbered(std::string_view s, std::size_t at, std::size_t name, std::size_t fewest, std::size_t most) {
    const auto after = at + name;
    if (const auto sep = separator_at(s, after); sep)
        if (const auto n = digits_at(s, after + sep, most); n >= fewest) return name + sep + n;
    if (const auto n = digits_at(s, after, most); n >= fewest) return name + n;
    return 0;
}
}  // namespace detail

// Length of the event code at `at`, or 0; ASCII case is ignored. Alternatives in the former
// pattern's order: M3 [sep] 1-3 digits | C [sep] 2-3 digits | ARTS|RTS|THK|TMKS 1-2 digits |
// RTSSP [digit].
inline std::size_t event_code_at(std::string_view s, std::size_t at) {
    using namespace detail;
    if (word_at(s, at, "m3"))
        if (const auto n = numbered(s, at, 2, 1, 3)) return n;
    if (word_at(s, at, "c"))
        if (const auto n = numbered(s, at, 1, 2, 3)) return n;
    for (const std::string_view name : {"arts", "rts", "thk", "tmks"})
        if (word_at(s, at, name))
            if (const auto n = digits_at(s, at + name.size(), 2)) return name.size() + n;
    if (word_at(s, at, "rtssp")) return 5 + digits_at(s, at + 5, 1);
    return 0;
}

// Successive non-overlapping event codes, leftmost first, as (position, length).
inline std::vector<std::pair<std::size_t, std::size_t>> event_codes(std::string_view s) {
    std::vector<std::pair<std::size_t, std::size_t>> found;
    for (std::size_t at = 0; at < s.size();) {
        if (const auto n = event_code_at(s, at)) {
            found.emplace_back(at, n);
            at += n;
        } else {
            ++at;
        }
    }
    return found;
}

// The share key of a MediaFire share path: /file/<key>[/<name>][/file][/], key ASCII letters and
// digits. The longest key and name are the only ones that can match (everything after them
// starts with '/'), so only the optional parts' combinations are tried.
inline std::optional<std::string> mediafire_share_key(std::string_view path) {
    constexpr std::string_view prefix = "/file/";
    if (!path.starts_with(prefix)) return std::nullopt;
    const auto rest = path.substr(prefix.size());
    std::size_t n = 0;
    while (n < rest.size() && ((rest[n] >= 'a' && rest[n] <= 'z') || (rest[n] >= 'A' && rest[n] <= 'Z') ||
                               (rest[n] >= '0' && rest[n] <= '9')))
        ++n;
    if (n == 0) return std::nullopt;
    const auto tail = rest.substr(n);
    for (const bool name : {true, false})
        for (const bool file : {true, false})
            for (const bool slash : {true, false}) {
                auto t = tail;
                if (name) {
                    if (t.size() < 2 || t[0] != '/' || t[1] == '/') continue;
                    const auto end = t.find('/', 1);
                    t.remove_prefix(end == std::string_view::npos ? t.size() : end);
                }
                if (file) {
                    if (!t.starts_with("/file")) continue;
                    t.remove_prefix(5);
                }
                if (slash) {
                    if (!t.starts_with('/')) continue;
                    t.remove_prefix(1);
                }
                if (t.empty()) return std::string(rest.substr(0, n));
            }
    return std::nullopt;
}
}  // namespace doujin::text_match
