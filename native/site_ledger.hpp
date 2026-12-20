#pragma once
// Every request made to the site, one line each, so that what was asked of it, how fast and how many at once can be
// looked back on. Lines are tab-separated: when it began (ms since the epoch), how long it took (ms), who asked
// (worker or player), the process, what it was, the method, the site's answer (0 for none), the system's error
// when there was no answer, the bytes received, and the address without its origin.
#include <algorithm>
#include <charconv>
#include <cstdint>
#include <filesystem>
#include <fstream>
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
    int opened_connection = -1;  // 1: this request opened a connection; 0: it used one already open; -1: not known
    int cookies_set = -1;        // how many cookies the answer set (never what they were); -1: not known
    int referer = -1;            // 1: the request named the page it came from; 0: it named none; -1: not known
    bool operator==(const Request&) const = default;
};

// The address without its origin.
inline std::string target(std::string_view url) {
    constexpr std::string_view origin = "https://doujinstyle.com";
    if (url.starts_with(origin)) url.remove_prefix(origin.size());
    return url.empty() ? "/" : std::string(url);
}

// What a request to the site is, from how it is made.
inline std::string kind(std::string_view method, std::string_view url) {
    if (method == "POST") return "lookup";
    const auto path = target(url);
    if (path.starts_with("/thumbs/") || path.starts_with("/covers/")) return "picture";
    const auto has = [&](std::string_view part) { return path.find(part) != path.npos; };
    if (has("p=page")) return "release page";
    if (has("p=home") || has("p=search") || has("p=random") || path == "/") return "list page";
    return "other";
}

inline std::string line(const Request& request) {
    auto clean = [](std::string text) {
        for (auto& c : text)
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        return text;
    };
    return std::to_string(request.started) + '\t' + std::to_string(request.took) + '\t' + clean(request.who) + '\t' +
           std::to_string(request.process) + '\t' + clean(request.kind) + '\t' + clean(request.method) + '\t' +
           std::to_string(request.status) + '\t' + std::to_string(request.error) + '\t' + std::to_string(request.bytes) +
           '\t' + clean(request.target) +
           (request.opened_connection < 0 && request.cookies_set < 0
                ? std::string{}
                : '\t' + std::to_string(request.opened_connection) + '\t' + std::to_string(request.cookies_set)) +
           '\n';
}

// One line without its line break; nothing for anything else.
inline std::optional<Request> read(std::string_view text) {
    std::vector<std::string_view> fields;
    for (auto rest = text;;) {
        const auto tab = rest.find('\t');
        fields.push_back(rest.substr(0, tab));
        if (tab == rest.npos) break;
        rest.remove_prefix(tab + 1);
    }
    if (fields.size() != 10 && fields.size() != 12) return {};
    Request request;
    const auto number = [&](std::size_t at, auto& value) {
        const auto [end, error] = std::from_chars(fields[at].data(), fields[at].data() + fields[at].size(), value);
        return error == std::errc{} && end == fields[at].data() + fields[at].size();
    };
    if (!number(0, request.started) || !number(1, request.took) || !number(3, request.process) || !number(6, request.status) ||
        !number(7, request.error) || !number(8, request.bytes))
        return {};
    request.who = fields[2];
    request.kind = fields[4];
    request.method = fields[5];
    request.target = fields[9];
    if (fields.size() == 12 && (!number(10, request.opened_connection) || !number(11, request.cookies_set))) return {};
    return request;
}

// Adds the request to the end of the file. Never throws: a record that cannot be kept must not stop the request.
inline void append(const std::filesystem::path& file, const Request& request) noexcept {
    try {
        std::ofstream out(file, std::ios::app | std::ios::binary);
        const auto text = line(request);
        out.write(text.data(), static_cast<std::streamsize>(text.size()));
    } catch (...) {
    }
}

struct Summary {
    std::size_t requests = 0, refused = 0, most_at_once = 0;
    std::map<std::string, std::size_t> by_kind;
    std::map<int, std::size_t> most_in;               // seconds -> the most requests begun within any such stretch
    std::map<int, std::size_t> before_first_refusal;  // seconds -> requests begun in that stretch before the first refusal
    std::int64_t first = 0, last = 0, first_refused = 0;
    std::size_t connections = 0;                      // requests known to have opened a connection
    std::map<int, std::size_t> most_connections_in;   // seconds -> the most connections opened within any such stretch
    struct Jobs {
        std::size_t count = 0;
        std::int64_t waited = 0, allowance = 0, ran = 0, saved = 0, told = 0;  // milliseconds, summed
    };
    std::map<std::string, Jobs> jobs;                 // "page job", "lookup job"
    std::map<std::string, std::size_t> not_asked;     // why something was not asked of the site -> how often
    std::size_t not_modified = 0, named_page = 0, named_no_page = 0;
    std::int64_t bytes = 0;
};

inline Request job(bool, std::int64_t, std::int64_t, double, double, double, double, double) { return {}; }
inline Request not_asked(std::int64_t, std::string_view) { return {}; }

// A request the site did not answer.
inline bool refused(const Request& request) { return request.status == 0 && request.error != 0; }

inline Summary summarise(std::vector<Request> history) {
    Summary seen;
    if (history.empty()) return seen;
    std::ranges::sort(history, {}, &Request::started);
    seen.requests = history.size();
    seen.first = history.front().started;
    seen.last = history.back().started;
    for (const auto& request : history) {
        ++seen.by_kind[request.kind];
        if (refused(request)) {
            ++seen.refused;
            if (!seen.first_refused) seen.first_refused = request.started;
        }
    }
    // The most begun within any stretch of each length: a stretch starts at a request and ends before its length.
    for (const int seconds : {1, 10, 60, 600, 3600}) {
        std::size_t most = 0, from = 0;
        for (std::size_t to = 0; to < history.size(); ++to) {
            while (history[to].started - history[from].started >= seconds * 1000LL) ++from;
            most = std::max(most, to - from + 1);
        }
        seen.most_in[seconds] = most;
    }
    // The most in flight at once: +1 where one begins, -1 where it ends, ends first at the same instant.
    std::vector<std::pair<std::int64_t, int>> edges;
    for (const auto& request : history) {
        edges.emplace_back(request.started, 1);
        edges.emplace_back(request.started + std::max<std::int64_t>(request.took, 0), -1);
    }
    std::ranges::sort(edges);
    std::size_t open = 0;
    for (const auto& [at, change] : edges) {
        (void)at;
        open = change > 0 ? open + 1 : open - 1;
        seen.most_at_once = std::max(seen.most_at_once, open);
    }
    // Connections opened: the same stretches, over the requests known to have opened one.
    std::vector<std::int64_t> opened;
    for (const auto& request : history)
        if (request.opened_connection == 1) opened.push_back(request.started);
    seen.connections = opened.size();
    for (const int seconds : {10, 60, 600, 3600}) {
        std::size_t most = 0, from = 0;
        for (std::size_t to = 0; to < opened.size(); ++to) {
            while (opened[to] - opened[from] >= seconds * 1000LL) ++from;
            most = std::max(most, to - from + 1);
        }
        seen.most_connections_in[seconds] = most;
    }
    if (seen.first_refused)
        for (const int seconds : {60, 600, 3600})
            seen.before_first_refusal[seconds] = static_cast<std::size_t>(std::ranges::count_if(history, [&](const Request& request) {
                return request.started < seen.first_refused && request.started >= seen.first_refused - seconds * 1000LL;
            }));
    return seen;
}

// The summary as lines a person can read.
inline std::string report(const Summary& seen) {
    std::string text = "requests: " + std::to_string(seen.requests) + "\nrefused: " + std::to_string(seen.refused) +
                       "\nmost at once: " + std::to_string(seen.most_at_once) + "\n";
    for (const auto& [name, count] : seen.by_kind) text += name + ": " + std::to_string(count) + "\n";
    for (const auto& [seconds, count] : seen.most_in)
        text += "most begun within " + std::to_string(seconds) + " s: " + std::to_string(count) + "\n";
    text += "connections opened: " + std::to_string(seen.connections) + "\n";
    for (const auto& [seconds, count] : seen.most_connections_in)
        text += "most connections opened within " + std::to_string(seconds) + " s: " + std::to_string(count) + "\n";
    if (seen.first_refused) {
        text += "first refused at (ms since the epoch): " + std::to_string(seen.first_refused) + "\n";
        for (const auto& [seconds, count] : seen.before_first_refusal)
            text += "begun in the " + std::to_string(seconds) + " s before it: " + std::to_string(count) + "\n";
    }
    return text;
}

// Where this process keeps the record; empty until it is told, and then nothing is recorded.
inline std::filesystem::path& file() {
    static std::filesystem::path kept;
    return kept;
}

// The requests recorded in a file, skipping anything that is not a request line.
inline std::vector<Request> read_file(const std::filesystem::path& from) {
    std::vector<Request> history;
    std::ifstream in(from, std::ios::binary);
    for (std::string text; std::getline(in, text);) {
        if (!text.empty() && text.back() == '\r') text.pop_back();
        if (auto request = read(text)) history.push_back(std::move(*request));
    }
    return history;
}

}  // namespace doujin::site_ledger
