#pragma once

// The release page's own cover (owner, 2026-12-05: "the 400 pixel artwork inside of the release page
// looks better than the 240 pixel one"). Each release page embeds its cover as a base64 data URI,
// about 400 px; indexing reads the page anyway, so the cover costs nothing more. Taken as it is: the
// first embedded JPEG or PNG, decoded and checked by its magic bytes, bounded against hostile sizes
// only. Portable.
#include "art_queue.hpp"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace doujin::page_cover {

namespace detail {
inline int sextet(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

// Standard base64 up to the closing quote; whitespace skipped; nullopt when broken or over `bound`.
inline std::optional<std::string> decode(std::string_view text, std::size_t bound) {
    std::string out;
    std::uint32_t bits = 0;
    int count = 0, padding = 0;
    for (const unsigned char c : text) {
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t') continue;
        if (c == '=') {
            ++padding;
            continue;
        }
        const auto value = sextet(c);
        if (value < 0 || padding) return std::nullopt;
        bits = (bits << 6) | static_cast<std::uint32_t>(value);
        if (++count == 4) {
            out.push_back(static_cast<char>((bits >> 16) & 0xff));
            out.push_back(static_cast<char>((bits >> 8) & 0xff));
            out.push_back(static_cast<char>(bits & 0xff));
            bits = 0;
            count = 0;
            if (out.size() > bound) return std::nullopt;
        }
    }
    if (count == 1 || padding > 2) return std::nullopt;
    if (count == 2) out.push_back(static_cast<char>((bits >> 4) & 0xff));
    if (count == 3) {
        out.push_back(static_cast<char>((bits >> 10) & 0xff));
        out.push_back(static_cast<char>((bits >> 2) & 0xff));
    }
    if (out.size() > bound) return std::nullopt;
    return out;
}
}  // namespace detail

inline std::optional<std::string> cover(std::string_view body, std::size_t bound = art_queue::art_ceiling) {
    for (std::size_t at = 0; (at = body.find("data:image/", at)) != body.npos;) {
        const auto kind_end = body.find(";base64,", at);
        if (kind_end == body.npos) return std::nullopt;
        const auto kind = body.substr(at + 11, kind_end - at - 11);
        const auto start = kind_end + 8;
        at = start;
        if (kind != "jpeg" && kind != "jpg" && kind != "png") continue;
        const auto end = body.find_first_of("\"')", start);
        if (end == body.npos) return std::nullopt;
        auto bytes = detail::decode(body.substr(start, end - start), bound);
        if (!bytes) return std::nullopt;
        const bool jpeg = bytes->size() >= 3 && static_cast<unsigned char>((*bytes)[0]) == 0xff &&
                          static_cast<unsigned char>((*bytes)[1]) == 0xd8 &&
                          static_cast<unsigned char>((*bytes)[2]) == 0xff;
        const bool png = bytes->starts_with("\x89PNG\r\n\x1a\n");
        if (!jpeg && !png) return std::nullopt;
        return bytes;
    }
    return std::nullopt;
}
}  // namespace doujin::page_cover
