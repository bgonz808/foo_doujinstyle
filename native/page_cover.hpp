#pragma once

// The release page's embedded cover, bounded against hostile sizes only.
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

// Only a relative covers/ link with a plain picture name, which may carry a stamp of digits ("?v=1623814685").
// `stamped`: with its stamp, when it has one.
inline std::optional<std::string> cover_link(std::string_view body, bool stamped = false) {
    for (std::size_t at = 0; (at = body.find("covers/", at)) != body.npos; at += 7) {
        const auto before = at >= 2 ? body.substr(at - 2, 2) : std::string_view{};
        if (before != "./" && (at == 0 || (body[at - 1] != '"' && body[at - 1] != '\'')))
            continue;  // relative to the page only
        // Up to its quote, or to the "&quot;" that stands for one inside an attribute.
        const auto end = body.find_first_of("\"')&", at);
        if (end == body.npos) return std::nullopt;
        auto name = body.substr(at + 7, end - at - 7);
        std::string_view stamp;
        if (const auto query = name.find('?'); query != name.npos) {
            stamp = name.substr(query);
            name = name.substr(0, query);
            if (stamp.size() < 4 || !stamp.starts_with("?v=") || stamp.find_first_not_of("0123456789", 3) != stamp.npos)
                continue;
        }
        const auto dot = name.find('.');
        if (name.empty() || dot == name.npos || dot == 0 || name.find('.', dot + 1) != name.npos) continue;
        bool plain = true;
        for (const unsigned char c : name.substr(0, dot))
            plain = plain && ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-');
        const auto extension = name.substr(dot + 1);
        if (!plain || (extension != "jpg" && extension != "jpeg" && extension != "png" && extension != "gif" &&
                       extension != "webp"))
            continue;
        return "covers/" + std::string(name) + (stamped ? std::string(stamp) : std::string());
    }
    return std::nullopt;
}

// The cover's link with the stamp the page gives it ("covers/548.jpg?v=1623814685"), which changes when the
// picture does; the plain link when the page gives none.
inline std::optional<std::string> stamped_cover_link(std::string_view body) { return cover_link(body, true); }

inline bool no_cover(std::string_view body) {
    const auto link = cover_link(body);
    return link && link->starts_with("covers/default_cover.");
}
}  // namespace doujin::page_cover
