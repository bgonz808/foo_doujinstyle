#pragma once

// Which hosts get HTTP/3: only one that advertised it (Alt-Svc, RFC 7838), and none that stalled before
// sending with it permitted. Host-agnostic, learned per process.
// The highest HTTP version a request may use: the global limit, a site's limit and what was learned
// (a limit, never forced). Sites remember the versions they offered and used, this session and latched.
#include "connection_reuse.hpp"
#include "third_party/json.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::http3 {

inline std::string host_key(std::string_view host) {
    std::string key(host);
    std::transform(key.begin(), key.end(), key.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return key;
}

inline bool offers_h3(std::string_view alt_svc) {
    while (!alt_svc.empty()) {
        const auto comma = alt_svc.find(',');
        auto entry = alt_svc.substr(0, comma);
        alt_svc = comma == std::string_view::npos ? std::string_view{} : alt_svc.substr(comma + 1);
        while (!entry.empty() && entry.front() == ' ') entry.remove_prefix(1);
        const auto protocol = entry.substr(0, entry.find('='));
        if (protocol == "h3" || protocol.starts_with("h3-")) return true;
    }
    return false;
}

inline bool stalled(double before_headers_seconds, double server_seconds) {
    return before_headers_seconds >= connection_reuse::stall_floor_seconds &&
           before_headers_seconds >= connection_reuse::stall_ratio * server_seconds;
}

enum class Version : std::uint8_t { http1_1 = 1, http2 = 2, http3 = 3 };

inline std::string_view label(Version version) {
    return version == Version::http3 ? "HTTP/3" : version == Version::http2 ? "HTTP/2" : "HTTP/1.1";
}

inline std::optional<Version> version_of(std::string_view text) {
    if (text == "HTTP/3") return Version::http3;
    if (text == "HTTP/2") return Version::http2;
    if (text == "HTTP/1.1" || text == "HTTP/1.x" || text == "HTTP/1.0") return Version::http1_1;
    return std::nullopt;
}

inline Version highest(Version global, std::optional<Version> site_limit, bool http3_allowed) {
    auto version = std::min(global, site_limit.value_or(global));
    if (version == Version::http3 && !http3_allowed) version = Version::http2;
    return version;
}

// The site a host belongs to: its last two labels, or three under a two-part public suffix.
inline std::string site_of(std::string_view host) {
    auto key = host_key(host);
    if (!key.empty() && key.find_first_not_of("0123456789.") == std::string::npos) return key;
    const auto last = key.rfind('.');
    if (last == std::string::npos || last == 0) return key;
    auto second = key.rfind('.', last - 1);
    if (second == std::string::npos) return key;
    static constexpr std::string_view two_part[] = {"co.nz", "co.uk", "co.jp", "ne.jp", "or.jp", "com.au", "com.br",
                                                   "co.kr", "com.cn", "com.tw", "com.hk"};
    const auto suffix = std::string_view(key).substr(second + 1);
    if (std::find(std::begin(two_part), std::end(two_part), suffix) != std::end(two_part) && second > 0) {
        const auto third = key.rfind('.', second - 1);
        second = third;
    }
    return second == std::string::npos ? key : key.substr(second + 1);
}

// What a site was seen to do: the highest version used, whether it offered HTTP/3, when last seen.
struct Seen {
    Version used = Version::http1_1;
    bool offered_h3 = false;
    std::int64_t last = 0;
};

struct SiteRow {
    std::string site;
    std::optional<Version> limit;
    std::optional<Seen> session, ever;
};

class Registry {
public:
    void advertised(std::string_view host) {
        std::lock_guard lock(mutex_);
        advertised_.insert(host_key(host));
    }

    // True the first time a host is reported.
    bool stalled_host(std::string_view host) {
        std::lock_guard lock(mutex_);
        return stalled_.insert(host_key(host)).second;
    }

    // Only a host that has advertised HTTP/3, whatever the request: tried on one that does not answer it, the
    // request waits out the attempt.
    bool allow(std::string_view host, bool) const {
        const auto key = host_key(host);
        std::lock_guard lock(mutex_);
        return !stalled_.contains(key) && advertised_.contains(key);
    }

    void set_global(Version version) {
        std::lock_guard lock(mutex_);
        global_ = version;
    }

    Version global() const {
        std::lock_guard lock(mutex_);
        return global_;
    }

    // The global and per-site limits, for the catalog worker process.
    std::string worker_limits_json() const {
        std::lock_guard lock(mutex_);
        auto sites = nlohmann::json::object();
        for (const auto& [site, version] : limits_) sites[site] = label(version);
        return nlohmann::json{{"global", label(global_)}, {"sites", std::move(sites)}}.dump();
    }

    void load_worker_limits(std::string_view text) {
        const auto json = nlohmann::json::parse(text, nullptr, false);
        std::lock_guard lock(mutex_);
        global_ = Version::http3;
        limits_.clear();
        if (!json.is_object()) return;
        if (const auto global = version_of(json.value("global", std::string()))) global_ = *global;
        if (const auto sites = json.find("sites"); sites != json.end() && sites->is_object())
            for (const auto& [site, version] : sites->items())
                if (version.is_string())
                    if (const auto parsed = version_of(version.get<std::string>())) limits_[site_of(site)] = *parsed;
    }

    void set_limit(std::string_view site, std::optional<Version> version) {
        std::lock_guard lock(mutex_);
        if (version) limits_[site_of(site)] = *version;
        else limits_.erase(site_of(site));
    }

    std::optional<Version> limit(std::string_view host) const {
        std::lock_guard lock(mutex_);
        const auto found = limits_.find(site_of(host));
        return found == limits_.end() ? std::nullopt : std::optional<Version>(found->second);
    }

    void observed(std::string_view host, Version used, bool offered_h3, std::int64_t now) {
        const auto site = site_of(host);
        std::lock_guard lock(mutex_);
        for (auto* seen : {&session_[site], &ever_[site]}) {
            seen->used = std::max(seen->used, used);
            seen->offered_h3 = seen->offered_h3 || offered_h3;
            seen->last = std::max(seen->last, now);
        }
    }

    std::vector<SiteRow> rows() const {
        std::lock_guard lock(mutex_);
        std::map<std::string, SiteRow> rows;
        for (const auto& [site, version] : limits_) rows[site].limit = version;
        for (const auto& [site, seen] : session_) rows[site].session = seen;
        for (const auto& [site, seen] : ever_) rows[site].ever = seen;
        std::vector<SiteRow> result;
        for (auto& [site, row] : rows) {
            row.site = site;
            result.push_back(std::move(row));
        }
        return result;
    }

    // The latched observations, the most recently seen sites first up to `keep`.
    std::string history_json(std::size_t keep = 200) const {
        std::lock_guard lock(mutex_);
        std::vector<std::pair<std::string, Seen>> sites(ever_.begin(), ever_.end());
        std::stable_sort(sites.begin(), sites.end(), [](const auto& a, const auto& b) { return a.second.last > b.second.last; });
        if (sites.size() > keep) sites.resize(keep);
        auto json = nlohmann::json::object();
        for (const auto& [site, seen] : sites)
            json[site] = {{"used", label(seen.used)}, {"h3", seen.offered_h3}, {"last", seen.last}};
        return json.dump();
    }

    void load_history(std::string_view text) {
        const auto json = nlohmann::json::parse(text, nullptr, false);
        if (!json.is_object()) return;
        std::lock_guard lock(mutex_);
        for (const auto& [site, entry] : json.items()) {
            if (!entry.is_object()) continue;
            const auto used = version_of(entry.value("used", std::string()));
            if (!used) continue;
            auto& seen = ever_[site_of(site)];
            seen.used = std::max(seen.used, *used);
            seen.offered_h3 = seen.offered_h3 || entry.value("h3", false);
            seen.last = std::max(seen.last, entry.value("last", std::int64_t{0}));
        }
    }

    std::string limits_json() const {
        std::lock_guard lock(mutex_);
        auto json = nlohmann::json::object();
        for (const auto& [site, version] : limits_) json[site] = label(version);
        return json.dump();
    }

    void load_limits(std::string_view text) {
        const auto json = nlohmann::json::parse(text, nullptr, false);
        if (!json.is_object()) return;
        std::lock_guard lock(mutex_);
        limits_.clear();
        for (const auto& [site, version] : json.items())
            if (version.is_string())
                if (const auto parsed = version_of(version.get<std::string>())) limits_[site_of(site)] = *parsed;
    }

private:
    mutable std::mutex mutex_;
    std::set<std::string> advertised_, stalled_;
    Version global_ = Version::http3;
    std::map<std::string, Version> limits_;
    std::map<std::string, Seen> session_, ever_;
};

inline Registry& registry() {
    static Registry hosts;
    return hosts;
}
}  // namespace doujin::http3
