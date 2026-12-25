#pragma once
// The site's addresses, written and read in one place: a release's page, a search, a page of the listing, and
// the page of random releases. Whatever takes an address from the listener (the search view, an opened or dropped
// link, a test list) reads it here, and whatever needs one builds it here. Nothing but the standard library.
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace doujin::discovery {
inline constexpr std::string_view origin = "https://doujinstyle.com";
inline constexpr std::string_view guides = "https://doujinstyle.com/?p=guides";

inline bool site_url(std::string_view url) {
    for (const auto host : {"https://doujinstyle.com", "https://www.doujinstyle.com"}) {
        const auto length = std::string_view(host).size();
        if (!url.starts_with(host)) continue;
        auto tail = url.substr(length);
        if (tail.starts_with(":443")) tail.remove_prefix(4);
        if (tail.empty() || tail.starts_with('/') || tail.starts_with('?'))
            return url.find_first_of("\\\r\n\t") == url.npos && url.find('\0') == url.npos;
    }
    return false;
}

inline std::string_view parameter(std::string_view url, std::string_view name) {
    const auto start = url.find('?');
    if (start == url.npos) return {};
    url.remove_prefix(start + 1);
    url = url.substr(0, url.find('#'));
    std::optional<std::string_view> result;
    while (!url.empty()) {
        const auto end = url.find('&');
        const auto pair = url.substr(0, end);
        const auto equals = pair.find('=');
        if (equals != pair.npos && pair.substr(0, equals) == name) {
            if (result) return {};
            result = pair.substr(equals + 1);
        }
        if (end == url.npos) break;
        url.remove_prefix(end + 1);
    }
    return result.value_or(std::string_view{});
}

inline std::optional<std::int64_t> integer(std::string_view value) {
    if (value.empty() || value.find_first_not_of("0123456789") != value.npos) return {};
    std::int64_t result = 0;
    const auto read = std::from_chars(value.data(), value.data() + value.size(), result);
    return read.ec == std::errc{} && read.ptr == value.data() + value.size() ? std::optional(result) : std::nullopt;
}

// Percent-encoding; `reserved` passes through, and `form` writes a space as "+".
inline std::string url_encode(std::string_view value, std::string_view reserved = {}, bool form = false) {
    constexpr std::string_view hex = "0123456789ABCDEF";
    std::string result;
    for (const unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') ||
            std::string_view("-._~").find(ch) != reserved.npos || reserved.find(ch) != reserved.npos) {  // NOLINT(bugprone-narrowing-conversions): ASCII byte lookup
            result += static_cast<char>(ch);
        } else if (form && ch == ' ') {
            result += '+';
        } else {
            result += '%';
            result += hex[ch >> 4];
            result += hex[ch & 15];
        }
    }
    return result;
}

// A form-encoded value as its bytes; nothing when an escape is malformed.
inline std::optional<std::string> form_decode(std::string_view value) {
    const auto digit = [](char c) -> int {
        return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
    };
    std::string result;
    for (std::size_t at = 0; at < value.size(); ++at) {
        if (value[at] == '+') {
            result += ' ';
        } else if (value[at] == '%') {
            if (at + 2 >= value.size()) return {};
            const int high = digit(value[at + 1]), low = digit(value[at + 2]);
            if (high < 0 || low < 0) return {};
            result += static_cast<char>(high * 16 + low);
            at += 2;
        } else {
            result += value[at];
        }
    }
    return result;
}

// `id` as a reference carries it.
inline std::string release_url(std::string_view id) {
    return std::string(origin) + "/?p=page&type=1&id=" + std::string(id);
}

inline std::string release_url(std::int64_t id) { return release_url(std::string_view(std::to_string(id))); }

// The site's own search kinds: every field, or tags.
inline bool search_kind(std::string_view kind) { return kind == "blanket" || kind == "tags"; }

// `page` counts from zero, as the site does.
inline std::string search_url(std::string_view kind, std::string_view query, std::int64_t page) {
    return std::string(origin) + "/?p=search&source=1&type=" + std::string(kind) + "&result=" +
           url_encode(query, {}, true) + "&page=" + std::to_string(page);
}

inline std::string listing_url(std::int64_t page) {
    return std::string(origin) + "/?p=home&page=" + std::to_string(page);
}

inline std::string random_url() { return std::string(origin) + "/?p=random"; }

// What a site address asks for.
struct SiteLink {
    enum class Kind { release, search, listing, random };
    Kind kind = Kind::release;
    std::int64_t release = 0;  // release
    std::string search;        // search: its kind
    std::string query;         // search: as typed
    std::int64_t page = 0;     // search, listing: from zero
    std::string named;         // release: its address by name ("/music/…") when it holds no id; `release` is then 0
    bool operator==(const SiteLink&) const = default;
};

// Reads an address as typed, pasted or dropped: with or without the scheme or "www."; nothing for an address that
// is not the site's or names no releases.
inline std::optional<SiteLink> read_link(std::string_view text) {
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t' || text.back() == '\r' || text.back() == '\n'))
        text.remove_suffix(1);
    std::string url(text);
    if (url.starts_with("http://")) url.replace(0, 7, "https://");
    else if (!url.starts_with("https://")) url.insert(0, "https://");
    if (!site_url(url)) return {};
    const auto page_of = [&]() -> std::optional<std::int64_t> {
        const auto given = parameter(url, "page");
        return given.empty() ? std::optional<std::int64_t>(0) : integer(given);
    };
    // A release by name, as the layout of 2026 addresses it: one name below /music/, with no id.
    constexpr std::string_view music = "/music/";
    const auto path_at = url.find('/', 8);
    auto path = path_at == url.npos ? std::string_view{} : std::string_view(url).substr(path_at);
    path = path.substr(0, path.find_first_of("?#"));
    if (path.starts_with(music)) {
        const auto name = path.substr(music.size());
        if (name.empty() || name.find('/') != name.npos) return {};
        return SiteLink{SiteLink::Kind::release, 0, {}, {}, 0, std::string(path)};
    }
    const auto p = parameter(url, "p");
    if (p == "page") {
        const auto id = integer(parameter(url, "id"));
        if (parameter(url, "type") != "1" || !id) return {};
        return SiteLink{SiteLink::Kind::release, *id, {}, {}, 0, {}};
    }
    if (p == "search") {
        const auto kind = parameter(url, "type");
        const auto query = form_decode(parameter(url, "result"));
        const auto page = page_of();
        if (!search_kind(kind) || !query || query->empty() || !page) return {};
        return SiteLink{SiteLink::Kind::search, 0, std::string(kind), *query, *page, {}};
    }
    if (p == "random") return SiteLink{SiteLink::Kind::random, 0, {}, {}, 0, {}};
    // The site's own address is its first page; another path names something else.
    if (p == "home" || (p.empty() && url.find('?') == url.npos && (path.empty() || path == "/"))) {
        const auto page = page_of();
        if (!page) return {};
        return SiteLink{SiteLink::Kind::listing, 0, {}, {}, *page, {}};
    }
    return {};
}

// The address of what a link asks for, as this module writes it.
inline std::string link_url(const SiteLink& link) {
    switch (link.kind) {
    case SiteLink::Kind::release: return link.release ? release_url(link.release) : std::string(origin) + link.named;
    case SiteLink::Kind::search: return search_url(link.search, link.query, link.page);
    case SiteLink::Kind::listing: return listing_url(link.page);
    default: return random_url();
    }
}

}  // namespace doujin::discovery
