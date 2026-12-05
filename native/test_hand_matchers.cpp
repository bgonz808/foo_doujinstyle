// The worker carries no std::regex (owner direction 2026-12-04: "we don't need regex"; MSVC's
// <regex> is large, and the two patterns are small). The hand-written matchers in text_match.hpp
// must find exactly what the regexes they replace found: the regexes live on here only as test
// oracles, compared over generated inputs built from the tokens each pattern cares about.
// (Word-boundary checks and event-code normalization around the matches are unchanged code.)
#include "text_match.hpp"
#include <cassert>
#include <cstdio>
#include <optional>
#include <random>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace {
using Spans = std::vector<std::pair<std::size_t, std::size_t>>;

// Oracle: the event-code regex formerly in doujin::bangumi::add_event_ids, as (position, length).
Spans regex_event_codes(const std::string& value) {
    static const std::regex pattern(
        R"((?:M3(?:-|‐|‑|–| )?[0-9]{1,3}|C(?:-|‐|‑|–| )?[0-9]{2,3}|(?:ARTS|RTS|THK|TMKS)[0-9]{1,2}|RTSSP[0-9]?))",
        std::regex::icase);
    Spans spans;
    for (std::sregex_iterator it(value.begin(), value.end(), pattern), end; it != end; ++it)
        spans.emplace_back(static_cast<std::size_t>(it->position()), static_cast<std::size_t>(it->length()));
    return spans;
}

// Oracle: the MediaFire share-path regex formerly in doujin::legacy_links::destination.
std::optional<std::string> regex_share_key(const std::string& path) {
    static const std::regex share(R"(^/file/([A-Za-z0-9]+)(?:/[^/]+)?(?:/file)?/?$)");
    std::smatch matched;
    if (!std::regex_match(path, matched, share)) return std::nullopt;
    return matched[1].str();
}

std::string join(std::mt19937& random, const std::vector<std::string>& tokens, unsigned most) {
    std::string out;
    for (auto n = random() % (most + 1); n > 0; --n) out += tokens[random() % tokens.size()];
    return out;
}
}  // namespace

int main() {
    using doujin::text_match::event_codes;
    using doujin::text_match::mediafire_share_key;
    // Known answers.
    assert(event_codes("at M3-45 and C102, ARTS3 / RTSSP") == Spans({{3, 5}, {13, 4}, {19, 5}, {27, 5}}));
    assert(event_codes("m3\xe2\x80\x93" "12") == Spans({{0, 7}}));  // en dash, any case
    assert(event_codes("M31234") == Spans({{0, 5}}) && event_codes("C1").empty());
    assert(mediafire_share_key("/file/abc123/a.zip/file") == std::optional<std::string>("abc123"));
    assert(mediafire_share_key("/file/abc123/") == std::optional<std::string>("abc123"));
    assert(mediafire_share_key("/file/abc123/a.zip/file/") == std::optional<std::string>("abc123"));
    assert(!mediafire_share_key("/file/abc/x/y") && !mediafire_share_key("/file//") && !mediafire_share_key("/file/"));
    assert(!mediafire_share_key("/file/ab-c") && !mediafire_share_key("/File/abc"));

    // Differential: generated inputs from the tokens each pattern cares about.
    std::mt19937 random(20261204);
    const std::vector<std::string> event_tokens{
        "M3", "m3", "M", "3", "C", "c", "ARTS", "arts", "RTS", "rts", "THK", "TMKS", "tmks", "RTSSP", "rtssp", "SP",
        "-", "\xe2\x80\x90", "\xe2\x80\x91", "\xe2\x80\x93", "\xe2\x80\x94", " ", "0", "1", "2", "9", "12", "345",
        "x", "_", "/", ",", "\xc3\xa9", "\xe6\xbc\xa2", "A", "S", "P", "K", "H", "T", "R"};
    for (int i = 0; i < 300000; ++i) {
        const auto value = join(random, event_tokens, 8);
        if (event_codes(value) != regex_event_codes(value)) {
            std::fprintf(stderr, "event codes differ for: %s\n", value.c_str());
            return 1;
        }
    }
    const std::vector<std::string> prefixes{"/file/", "/file/", "/file/", "/file", "/files/", "/File/", "", "/file//",
                                            "file/"};
    const std::vector<std::string> path_tokens{"a", "Z", "9", "abc123", "/", "/", "file", "/file", "x.zip", ".",
                                               " ", "-", "_", "\xc3\xa9", "?", "files"};
    for (int i = 0; i < 300000; ++i) {
        const auto path = prefixes[random() % prefixes.size()] + join(random, path_tokens, 6);
        if (mediafire_share_key(path) != regex_share_key(path)) {
            std::fprintf(stderr, "share key differs for: %s\n", path.c_str());
            return 1;
        }
    }
}
