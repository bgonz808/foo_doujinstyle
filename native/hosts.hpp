#pragma once
// The hosts we read, one row each (#161). What the rest of the code asks of a host it asks here.
#include "descriptor.hpp"
#include "mediafire_page.hpp"
#include "mega_folder.hpp"

#include <array>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

namespace doujin::hosts {

enum class Resolve { link, share_page, api };  // where the file's address comes from: the link itself, a page, an API
enum class Ranges { header, address };         // how a range is asked for: a Range header, or in the address
enum class Decode { none, mega };              // what is done to the bytes that arrive

struct Name {
    std::string_view name;
    bool subdomains;  // names below it are the family's too
};

struct Host {
    std::string_view family;                // as the catalog keeps it
    const char* label;                      // as the statistics name it
    std::span<const Name> names;            // host names of the family
    std::span<const std::string_view> web;  // names a link may be written to as plain http: read as https
    Resolve resolve;
    Ranges ranges;
    Decode decode;
};

namespace detail {
inline bool mediafire_link(std::string_view url) {
    // What follows a '#' is not part of a MediaFire file's address (an uploader's file name may hold one).
    const auto address = url.substr(0, url.find('#'));
    return mediafire_index_url(address, true) || mediafire_index_url(address, false);
}
inline bool mega_link(std::string_view url) {
    if (mega::is_folder_link(url)) return true;  // a folder, or a folder or file inside one
    (void)parse_mega_link(url);
    return true;
}
inline constexpr Name mediafire_names[] = {{"mediafire.com", true}};
inline constexpr std::string_view mediafire_web[] = {"mediafire.com", "www.mediafire.com"};
// One file directly below a host name, over https: "https://<name>/<file>", nothing more.
inline bool file_below(std::string_view url, std::string_view name) {
    validate_url(url);
    constexpr std::string_view scheme = "https://";
    if (!url.starts_with(scheme)) return false;
    url.remove_prefix(scheme.size());
    if (!url.starts_with(name) || url.size() < name.size() + 2 || url[name.size()] != '/') return false;
    const auto file = url.substr(name.size() + 1);
    return file.find_first_of("/?#") == file.npos;
}
inline bool catbox_link(std::string_view url) { return file_below(url, "files.catbox.moe"); }
inline constexpr Name catbox_names[] = {{"files.catbox.moe", false}};
inline constexpr Name mega_names[] = {{"mega.nz", true}, {"mega.co.nz", false}};
inline constexpr std::string_view mega_web[] = {"mega.nz", "www.mega.nz", "mega.co.nz"};
}  // namespace detail

// In the order copies are tried.
inline constexpr Host table[] = {
    {"mediafire.com", "MediaFire", detail::mediafire_names, detail::mediafire_web, Resolve::share_page, Ranges::header,
     Decode::none},
    {"mega.nz", "MEGA", detail::mega_names, detail::mega_web, Resolve::api, Ranges::address, Decode::mega},
    {"files.catbox.moe", "catbox", detail::catbox_names, {}, Resolve::link, Ranges::header, Decode::none},
};

namespace detail {
// Whether a link is one we can read, row for row with the table. Kept apart from it, so that code that only asks
// which hosts are read does not need the link rules' own code.
inline constexpr bool (*links[])(std::string_view url) = {mediafire_link, mega_link, catbox_link};
static_assert(std::size(links) == std::size(table));
}  // namespace detail

inline const Host* of(std::string_view family) {
    for (const auto& host : table)
        if (host.family == family) return &host;
    return nullptr;
}

// The family a host name belongs to; a name we do not read is its own family.
inline std::string family(std::string_view hostname) {
    for (const auto& host : table)
        for (const auto& name : host.names)
            if (hostname == name.name || (name.subdomains && hostname.size() > name.name.size() &&
                                          hostname.ends_with(name.name) &&
                                          hostname[hostname.size() - name.name.size() - 1] == '.'))
                return std::string(host.family);
    return std::string(hostname);
}

inline bool reads(std::string_view family) { return of(family) != nullptr; }

// Whether a link kept under a family is one we can read.
inline bool readable(std::string_view family, std::string_view url) {
    const auto* host = of(family);
    if (!host) return false;
    try {
        return detail::links[host - table](url);
    } catch (const std::exception&) {
        return false;
    }
}

// Whether an address is a file on a host whose link is the file itself (no page, no API): it is asked for as it is.
inline bool plain_file(std::string_view url) {
    for (std::size_t row = 0; row < std::size(table); ++row)
        if (table[row].resolve == Resolve::link) {
            try {
                if (detail::links[row](url)) return true;
            } catch (const std::exception&) {
            }
        }
    return false;
}

// SQL list of the families read, e.g. ('mediafire.com','mega.nz'); the values are this table's constants, never input.
inline std::string families_sql() {
    std::string out = "(";
    for (const auto& host : table) {
        if (out.size() > 1) out += ',';
        out += '\'';
        out += host.family;
        out += '\'';
    }
    return out + ")";
}

// SQL that ranks a host column in the order copies are tried; a host not read comes last.
inline std::string order_sql(std::string_view column) {
    std::string out = "CASE ";
    out += column;
    std::size_t rank = 0;
    for (const auto& host : table) {
        out += " WHEN '";
        out += host.family;
        out += "' THEN " + std::to_string(rank++);
    }
    return out + " ELSE " + std::to_string(rank) + " END";
}

// Whether a link written as plain http to this host name is read as the same address over https.
inline bool https_only_name(std::string_view hostname) {
    for (const auto& host : table)
        for (const auto name : host.web)
            if (hostname == name) return true;
    return false;
}

}  // namespace doujin::hosts
