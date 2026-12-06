#pragma once

// Which hosts get HTTP/3: archive ranges only where a host advertised it (Alt-Svc, RFC 7838), and
// no host that stalled before sending with it permitted. Host-agnostic, learned per process.
#include "connection_reuse.hpp"
#include <algorithm>
#include <cctype>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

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

    bool allow(std::string_view host, bool archive_range) const {
        const auto key = host_key(host);
        std::lock_guard lock(mutex_);
        if (stalled_.contains(key)) return false;
        return !archive_range || advertised_.contains(key);
    }

private:
    mutable std::mutex mutex_;
    std::set<std::string> advertised_, stalled_;
};

inline Registry& registry() {
    static Registry hosts;
    return hosts;
}
}  // namespace doujin::http3
