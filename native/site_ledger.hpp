#pragma once
// Every request made to the site, one line each, for looking back.
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::site_ledger {

struct Request {
    std::int64_t started = 0;  // milliseconds since the epoch
    std::int64_t took = 0;     // milliseconds
    std::string who;           // "worker" or "player"
    std::int64_t process = 0;
    std::string kind, method;
    int status = 0;            // the site's answer; zero when there was none
    std::int64_t error = 0;    // the system's error when there was no answer
    std::int64_t bytes = 0;
    std::string target;        // the address without its origin
    bool operator==(const Request&) const = default;
};

struct Summary {
    std::size_t requests = 0, refused = 0, most_at_once = 0;
    std::map<std::string, std::size_t> by_kind;
    std::map<int, std::size_t> most_in;               // seconds -> the most requests begun within any such stretch
    std::map<int, std::size_t> before_first_refusal;  // seconds -> requests begun in that stretch before the first refusal
    std::int64_t first = 0, last = 0, first_refused = 0;
};

inline std::string kind(std::string_view, std::string_view) { return {}; }
inline std::string target(std::string_view) { return {}; }
inline std::string line(const Request&) { return {}; }
inline std::optional<Request> read(std::string_view) { return {}; }
inline void append(const std::filesystem::path&, const Request&) {}
inline Summary summarise(const std::vector<Request>&) { return {}; }
inline std::string report(const Summary&) { return {}; }

}  // namespace doujin::site_ledger
