#pragma once
// The hosts we read, one row each (#161). What the rest of the code asks of a host it asks here.
#include "descriptor.hpp"
#include "mediafire_http.hpp"

#include <array>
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
    bool (*link)(std::string_view url);     // whether a link is one we can read
    Resolve resolve;
    Ranges ranges;
    Decode decode;
};

inline const Host* of(std::string_view) { return nullptr; }
inline std::string family(std::string_view hostname) { return std::string(hostname); }
inline bool reads(std::string_view) { return false; }
inline bool readable(std::string_view, std::string_view) { return false; }
inline std::string families_sql() { return {}; }
inline std::string order_sql(std::string_view) { return {}; }
inline bool https_only_name(std::string_view) { return false; }

}  // namespace doujin::hosts
