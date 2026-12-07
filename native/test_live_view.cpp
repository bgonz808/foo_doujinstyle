// The Live page: each host's first byte, throughput, the grid spacing they give and its pushback; the session's read
// time split, bytes fetched and delivered, and inflating.
#include "live_view.hpp"
#include <cassert>
#include <cstdint>

int main() {
    constexpr double mib = 1024.0 * 1024.0;
    doujin::LiveSnapshot live;
    doujin::LiveHost mediafire;
    mediafire.name = "MediaFire";
    mediafire.first_byte_reused = 0.18;
    mediafire.first_byte_new = 0.42;
    mediafire.throughput_reused = 2 * mib;
    mediafire.throughput_new = 1.5 * mib;
    mediafire.streamed = 10.5 * mib;
    mediafire.open = 2;
    mediafire.limit = 4;
    mediafire.rate_limited = 2;
    live.hosts.push_back(mediafire);
    live.work.reads = 1204;
    live.work.memory_reads = 900;
    live.work.read_ns = 10'000'000'000;
    live.work.inflate_ns = 2'000'000'000;
    live.work.memory_ns = 1'000'000'000;
    live.work.wait_ns = 500'000'000;
    live.work.delivered = static_cast<std::uint64_t>(1536 * mib);
    live.work.inflated = static_cast<std::uint64_t>(700 * mib);
    live.work.restarts = 14;
    live.work.restored = 9;
    live.work.restored_sticky = 3;
    live.fetched = static_cast<std::uint64_t>(412 * mib);

    const auto groups = doujin::live_groups(live);
    assert(groups.size() == 2 && groups[0].heading == "Hosts" && groups[1].heading == "Reading (this session)");

    // A host: no bar; its grid spacing from (0.5 s - first byte) x throughput, reused connections first.
    const auto& host = groups[0].rows[0];
    assert(host.name == "MediaFire" && host.used == 0 && host.bound == 0);
    assert(host.held == "grid spacing 1 MiB" && host.limit == "2 of 4 connections");
    assert(host.summary == "first byte 180 ms reused, 420 ms new \xc2\xb7 2 MiB/s reused, 1.5 MiB/s new, 10.5 MiB/s streamed");
    assert(host.details == "pushback: 2 rate limited, 0 server errors");

    // Read time: the time inside decoders' read calls, split; each part its own colour.
    const auto& time = groups[1].rows[0];
    assert(time.name == "Read time" && time.held == "10.0 s" && time.limit.empty() && time.used == time.bound);
    assert(time.segments.size() == 4 && time.segments[0].label == "fetching and other" &&
           time.segments[0].bytes == 6'500'000'000 && time.segments[1].label == "inflating" &&
           time.segments[2].label == "from memory" && time.segments[3].label == "waiting");
    assert(time.segments[0].color != time.segments[1].color && time.segments[1].color != time.segments[2].color);
    assert(time.summary == "1,204 reads \xc2\xb7 900 from memory (75%)");
    assert(time.read_label == "reads" && time.write_label.empty() && host.read_label.empty() &&
           host.write_label == "pushback events");

    const auto& flow = groups[1].rows[1];
    assert(flow.name == "Fetched and delivered" && flow.used == 0);
    assert(flow.summary == "fetched 412 MiB \xc2\xb7 delivered 1.5 GiB to decoders");

    const auto& inflate = groups[1].rows[2];
    assert(inflate.name == "Inflating" && inflate.summary == "700 MiB at 350 MiB/s \xc2\xb7 14 restarts, 9 from cursors (3 sticky)");

    // Copy on the Live page: no cache total; rows that are not byte counts give their labels and summary as they are.
    const auto report = doujin::cache_report(groups, false);
    assert(report.starts_with("Hosts\r\n  MediaFire: grid spacing 1 MiB, 2 of 4 connections \xc2\xb7 first byte 180 ms reused"));
    assert(report.find("\r\n  Read time: 10.0 s \xc2\xb7 1,204 reads") != std::string::npos);

    {
        // A service's servers under one row (grouped by the session that used them): its front end and its downloads.
        doujin::LiveSnapshot grouped;
        doujin::LiveHost service;
        service.name = "MediaFire";
        service.servers = {{"MediaFire", 0, 8, 0, false},
                           {"download1588.mediafire.com", 1, 8, 0, true},
                           {"download848.mediafire.com", 0, 8, 0, true}};
        grouped.hosts.push_back(service);
        const auto row = doujin::live_groups(grouped)[0].rows[0];
        assert(row.limit == "1 open \xc2\xb7 2 download servers");
        assert(row.details.find("front end: 0 of 8 connections") != std::string::npos);
        assert(row.details.find("download1588.mediafire.com: 1 of 8 connections") != std::string::npos);
    }

    {
        // The host filter narrows the hosts (MediaFire, MEGA, or direct links: everything else); reading stays whole.
        doujin::LiveSnapshot several;
        for (const auto* name : {"MediaFire", "MEGA", "files.example.org"}) {
            doujin::LiveHost one;
            one.name = name;
            several.hosts.push_back(one);
        }
        using doujin::stats::Host;
        const auto only = [&](std::optional<Host> filter) { return doujin::live_groups(several, filter); };
        assert(only(std::nullopt)[0].rows.size() == 3);
        assert(only(Host::mediafire)[0].rows.size() == 1 && only(Host::mediafire)[0].rows[0].name == "MediaFire");
        assert(only(Host::mega)[0].rows.size() == 1 && only(Host::mega)[0].rows[0].name == "MEGA");
        assert(only(Host::direct)[0].rows.size() == 1 && only(Host::direct)[0].rows[0].name == "files.example.org");
        assert(only(Host::direct)[1].rows.size() == 3);
    }

    // Caches rows carry their bar labels too.
    doujin::CacheSnapshot caches;
    caches.start_bytes = units::mebi{2};
    caches.start_budget = units::mebi{64};
    const auto start = doujin::cache_groups(caches, {})[0].rows[0];
    assert(start.held == "2 MiB" && start.limit == "64 MiB" && start.segments[0].color == -1);
}
