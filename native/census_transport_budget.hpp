#pragma once
// Optional dedicated census scope. Counts application WinHTTP exchanges and
// request/response BODY bytes, not TCP/TLS/header bytes or OS retransmissions.
// Single worker only. Scope is explicitly propagated to native fetch threads.
#include "catalog_robots_advisory.hpp"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <optional>
#include <string>
#include <string_view>
#include <thread>

namespace doujin::census_transport {
inline constexpr std::uint64_t max_requests=24, max_bytes=4*1024*1024;
inline constexpr std::uint64_t origin_requests=18, origin_bytes=3*1024*1024;
enum class Origin : std::size_t {site, mediafire, mega, count};

inline Origin origin(std::string_view host) {
    if (host=="doujinstyle.com" || host=="www.doujinstyle.com") return Origin::site;
    if (host=="mediafire.com" || host.ends_with(".mediafire.com")) return Origin::mediafire;
    if (host=="g.api.mega.co.nz" || host.ends_with(".userstorage.mega.co.nz") ||
        host.ends_with(".userstorage.mega.nz") || host.ends_with(".userstorage.mega.io"))
        return Origin::mega;
    throw std::runtime_error("Census transport destination denied");
}

struct Counts {std::uint64_t requests=0, sent=0, received=0;};

class Budget {
public:
    using Clock=std::chrono::steady_clock;
    explicit Budget(bool pace=true, std::optional<Origin> permitted=std::nullopt,
                    unsigned delay_seconds=1, std::string site_policy={})
        : pacing_(pace), deadline_(Clock::now()+std::chrono::seconds(90)), permitted_(permitted),
          delay_(delay_seconds), site_policy_(std::move(site_policy)) {
        if (delay_seconds<1 || delay_seconds>60 || site_policy_.size()>65536)
            throw std::runtime_error("Invalid census pacing or policy");
    }
    Counts total;
    std::array<Counts,static_cast<std::size_t>(Origin::count)> families{};
    std::string pause;
    void begin(std::string_view host, bool tls, unsigned port, std::uint64_t sent, std::string_view path="/") {
        check();
        if (!tls || port!=443) stop("Census transport destination denied");
        Origin family;
        try { family=origin(host); }
        catch (const std::runtime_error&) { stop("Census transport destination denied"); }
        if (permitted_ && family!=*permitted_) stop("Census cross-family exchange denied");
        if (family==Origin::site && !site_policy_.empty()) {
            const auto verdict=robots_advisory::inspect(site_policy_,path);
            if (verdict.excluded || verdict.ambiguous) stop("Census site path policy denied");
        }
        auto& c=families[static_cast<std::size_t>(family)];
        if (total.requests>=max_requests || c.requests>=origin_requests)
            stop("Census exchange budget exhausted");
        if (sent>remaining(total,max_bytes) || sent>remaining(c,origin_bytes))
            stop("Census body budget exhausted");
        if (pacing_ && last_!=Clock::time_point{})
            std::this_thread::sleep_until(last_+delay_);
        check();
        active_=family;
        last_=Clock::now();
        ++total.requests; ++c.requests;
        total.sent+=sent; c.sent+=sent;
    }
    void status(unsigned code) {
        if (code==429) stop("Census HTTP 429: operator review required");
        if (code==401 || code==403 || code==503)
            stop("Census HTTP policy or service pause");
    }
    std::uint64_t limit(std::uint64_t wanted) {
        check();
        if (!active_.has_value()) stop("Census body read without exchange");
        auto& c=families[static_cast<std::size_t>(*active_)];
        auto allowed=std::min({wanted,remaining(total,max_bytes),remaining(c,origin_bytes)});
        if (!allowed && wanted) stop("Census body budget exhausted");
        return allowed;
    }
    void received(std::uint64_t count) {
        if (!active_.has_value()) stop("Census body read without exchange");
        auto& c=families[static_cast<std::size_t>(*active_)];
        if (count>remaining(total,max_bytes) || count>remaining(c,origin_bytes))
            stop("Census body accounting violation");
        total.received+=count; c.received+=count;
    }
private:
    bool pacing_;
    Clock::time_point deadline_,last_{};
    std::optional<Origin> permitted_,active_;
    std::chrono::seconds delay_;
    std::string site_policy_;
    static std::uint64_t remaining(const Counts& c,std::uint64_t cap) {
        return cap-c.sent-c.received;
    }
    void check() {
        if (!pause.empty()) throw std::runtime_error(pause);
        if (Clock::now()>=deadline_) stop("Census elapsed budget exhausted");
    }
    [[noreturn]] void stop(const char* reason) {
        pause=reason;
        throw std::runtime_error(reason);
    }
};

inline thread_local Budget* current=nullptr;
class Scope {
    Budget* previous_;
public:
    explicit Scope(Budget* value) : previous_(current) {current=value;}
    ~Scope() {current=previous_;}
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
};
}
