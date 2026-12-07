#pragma once

// The Live page: each host's measured first byte and throughput, the grid spacing they give, its connections and
// pushback; the session's read time split, bytes fetched and delivered, and inflating. Its rows are the Caches page's
// (cache_usage.hpp), so one drawing serves both.
#include <chrono>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
#include "cache_usage.hpp"
#include "checkpoint_index.hpp"
#include "start_stats.hpp"
#include "start_timeline.hpp"
#include "trace_time.hpp"

namespace doujin {

// One server under a service (the per-host gate's key): its page or API (front end) or a download server.
struct LiveServer {
    std::string host;
    std::size_t open = 0, limit = 0;
    double waiting = 0;
    bool content = true;
};

struct LiveHost {
    std::string name;
    std::optional<double> first_byte_new, first_byte_reused, throughput_new, throughput_reused, streamed;
    std::size_t open = 0, limit = 0;  // requests in flight and the host's current limit (a host without servers)
    double waiting = 0;               // seconds of back-off left
    std::uint64_t rate_limited = 0, server_errors = 0;
    std::vector<LiveServer> servers;  // a service's front end and download servers, by the sessions that used them
};

struct LiveSnapshot {
    std::vector<LiveHost> hosts;
    timeline::Work work;      // the session's (timeline::session())
    std::uint64_t fetched = 0;  // response bytes every archive session received
};

// `service`: only that service's row (direct: every origin that is not a hoster's); the reading rows stay whole.
inline std::vector<CacheGroup> live_groups(const LiveSnapshot& live, std::optional<stats::Host> service = std::nullopt) {
    using namespace cache_text;
    const auto seconds = [](double value) { return trace_duration(value); };
    const auto per_second = [](double value) { return iec_label(value) + "/s"; };

    CacheGroup hosts{"Hosts", {}};
    const auto shown = [&](const std::string& name) {
        if (!service) return true;
        const bool mediafire = name == stats::host_names[0], mega = name == stats::host_names[1];
        return *service == stats::Host::mediafire ? mediafire : *service == stats::Host::mega ? mega : !mediafire && !mega;
    };
    for (const auto& host : live.hosts) {
        if (!shown(host.name)) continue;
        std::string first, flow;
        if (host.first_byte_reused) first += seconds(*host.first_byte_reused) + " reused";
        if (host.first_byte_new) first += (first.empty() ? "" : ", ") + seconds(*host.first_byte_new) + " new";
        if (host.throughput_reused) flow += per_second(*host.throughput_reused) + " reused";
        if (host.throughput_new) flow += (flow.empty() ? "" : ", ") + per_second(*host.throughput_new) + " new";
        if (host.streamed) flow += (flow.empty() ? "" : ", ") + per_second(*host.streamed) + " streamed";
        CacheRow row;
        row.name = host.name;
        row.held = "grid spacing " + size(grid_spacing_for(host.throughput_reused ? host.throughput_reused : host.throughput_new,
                                                           host.first_byte_reused ? host.first_byte_reused : host.first_byte_new));
        row.limit = std::to_string(host.open) + " of " + count_of(host.limit, "connection");
        std::string servers;
        if (!host.servers.empty()) {
            std::size_t open = 0, downloads = 0;
            for (const auto& server : host.servers) {
                open += server.open;
                downloads += server.content;
                servers += dot + (server.content ? server.host : std::string("front end")) + ": " +
                           std::to_string(server.open) + " of " + count_of(server.limit, "connection") +
                           (server.waiting > 0 ? " (backing off " + seconds(server.waiting) + ")" : "");
            }
            row.limit = std::to_string(open) + " open" + dot + count_of(downloads, "download server");
        }
        row.summary = (first.empty() ? std::string("first byte not measured yet") : "first byte " + first) +
                      (flow.empty() ? std::string() : dot + flow);
        row.details = "pushback: " + std::to_string(host.rate_limited) + " rate limited, " +
                      count_of(host.server_errors, "server error");
        if (host.waiting > 0) row.details += dot + "backing off " + seconds(host.waiting);
        row.details += servers;
        row.writes = host.rate_limited + host.server_errors;
        row.write_label = "pushback events";
        hosts.rows.push_back(std::move(row));
    }

    const auto& work = live.work;
    const auto accounted = work.inflate_ns + work.memory_ns + work.wait_ns;
    const auto others = work.read_ns > accounted ? work.read_ns - accounted : 0;
    CacheRow time;
    time.name = "Read time";
    time.used = time.bound = work.read_ns;
    time.segments = {{"fetching and other", others, false, 2}, {"inflating", work.inflate_ns, false, 3},
                     {"from memory", work.memory_ns, false, 4}, {"waiting", work.wait_ns, false, 5}};
    time.held = seconds(static_cast<double>(work.read_ns) / 1e9);
    time.summary = count_of(work.reads, "read") + dot + timeline::grouped(work.memory_reads) + " from memory (" +
                   std::to_string(work.reads ? std::lround(100.0 * static_cast<double>(work.memory_reads) /
                                                           static_cast<double>(work.reads))
                                             : 0L) +
                   "%)";
    for (const auto& part : time.segments)
        time.details += (time.details.empty() ? "" : dot) + part.label + " " + seconds(static_cast<double>(part.bytes) / 1e9);
    time.reads = work.reads;
    time.read_label = "reads";

    CacheRow flow;
    flow.name = "Fetched and delivered";
    flow.summary = "fetched " + size(live.fetched) + dot + "delivered " + size(work.delivered) + " to decoders";
    flow.details = "bytes the archive sessions received" + dot + "bytes decoders read, inflated where compressed";

    CacheRow inflate;
    inflate.name = "Inflating";
    inflate.summary = work.inflate_ns
        ? size(work.inflated) + " at " + per_second(static_cast<double>(work.inflated) / (static_cast<double>(work.inflate_ns) / 1e9)) +
              dot + count_of(work.restarts, "restart") + ", " + std::to_string(work.restored) + " from cursors (" +
              std::to_string(work.restored_sticky) + " sticky)"
        : std::string("nothing inflated yet");
    inflate.details = "restarts from cursors begin at a restore point instead of the member's start";

    return {std::move(hosts), {"Reading (this session)", {std::move(time), std::move(flow), std::move(inflate)}}};
}

// The plugin's measurements now (component.cpp); the Statistics page draws them (search.cpp).
LiveSnapshot live_snapshot();

// Times one of our startup handlers (our work at foobar2000's startup); the console's startup line adds them up
// (component.cpp).
class StartupWork {
public:
    StartupWork() = default;
    ~StartupWork();
    StartupWork(const StartupWork&) = delete;
    StartupWork& operator=(const StartupWork&) = delete;

private:
    std::chrono::steady_clock::time_point began_ = std::chrono::steady_clock::now();
};
}  // namespace doujin
