// HTTP/3 only where a host offers it and does not stall with it.
#include "http3_policy.hpp"
#include <cassert>

int main() {
    using namespace doujin::http3;

    // Alt-Svc (RFC 7838) entries that offer HTTP/3, final or draft.
    assert(offers_h3("h3=\":443\"; ma=86400"));
    assert(offers_h3("h3-29=\":443\", h2=\":443\""));
    assert(offers_h3(" h2=\":443\", h3=\":443\""));
    assert(!offers_h3("h2=\":443\""));
    assert(!offers_h3("clear"));
    assert(!offers_h3(""));

    // A request with HTTP/3 permitted that waited far longer for its headers than the server took.
    assert(stalled(10.7, 0.554));
    assert(stalled(12.0, 2.0));
    assert(!stalled(1.45, 0.167));  // under the floor
    assert(!stalled(6.0, 2.0));     // under the ratio

    // HTTP/3 is tried only with a host that has advertised it, whatever the request: tried on a host that does not
    // answer it, the first request waits out the attempt (20 to 30 s, seen on an API host). A host that stalled is
    // not tried again.
    Registry hosts;
    assert(!hosts.allow("download1.example.com", true));
    assert(!hosts.allow("download1.example.com", false));
    assert(!hosts.allow("api.example.com", false));
    hosts.advertised("Download1.Example.com");
    assert(hosts.allow("download1.example.com", true) && hosts.allow("download1.example.com", false));
    assert(hosts.stalled_host("download1.example.com"));
    assert(!hosts.stalled_host("DOWNLOAD1.example.com"));  // reported once
    assert(!hosts.allow("download1.example.com", true));
    assert(!hosts.allow("download1.example.com", false));
    assert(!hosts.allow("www.example.com", false));

    // Versions: a highest-allowed limit, never forced; HTTP/1.1 is always allowed.
    assert(label(Version::http1_1) == "HTTP/1.1" && label(Version::http2) == "HTTP/2" && label(Version::http3) == "HTTP/3");
    assert(version_of("HTTP/1.x") == Version::http1_1 && version_of("HTTP/2") == Version::http2);
    assert(version_of("HTTP/3") == Version::http3 && !version_of("SPDY"));
    assert(highest(Version::http3, std::nullopt, true) == Version::http3);
    assert(highest(Version::http3, std::nullopt, false) == Version::http2);   // host has not shown HTTP/3, or stalled
    assert(highest(Version::http3, Version::http2, true) == Version::http2);  // the site's limit
    assert(highest(Version::http2, Version::http3, true) == Version::http2);  // the global limit
    assert(highest(Version::http1_1, std::nullopt, true) == Version::http1_1);

    // Sites group a provider's many hosts; two-part public suffixes keep a third label.
    assert(site_of("download1234.mediafire.com") == "mediafire.com");
    assert(site_of("gfs270n123.userstorage.MEGA.co.nz") == "mega.co.nz");
    assert(site_of("mega.nz") == "mega.nz" && site_of("doujinstyle.com") == "doujinstyle.com");
    assert(site_of("127.0.0.1") == "127.0.0.1" && site_of("localhost") == "localhost");

    // A site's limit applies to every host of the site.
    Registry sites;
    sites.set_limit("mediafire.com", Version::http2);
    assert(sites.limit("download9.mediafire.com") == Version::http2 && !sites.limit("mega.nz"));
    sites.set_limit("mediafire.com", std::nullopt);
    assert(!sites.limit("download9.mediafire.com"));

    // Observations: this session, and latched over time (the highest offered and used, and when last seen).
    sites.load_history(R"({"mega.nz":{"used":"HTTP/3","h3":true,"last":100}})");
    sites.observed("eu.api.mega.nz", Version::http2, false, 200);
    sites.observed("download9.mediafire.com", Version::http2, true, 300);
    const auto rows = sites.rows();
    assert(rows.size() == 2 && rows[0].site == "mediafire.com" && rows[1].site == "mega.nz");
    assert(rows[1].session && rows[1].session->used == Version::http2 && !rows[1].session->offered_h3);  // NOLINT(bugprone-unchecked-optional-access): checked in this expression
    assert(rows[1].ever && rows[1].ever->used == Version::http3 && rows[1].ever->offered_h3 && rows[1].ever->last == 200);  // NOLINT(bugprone-unchecked-optional-access): checked in this expression
    assert(rows[0].session->offered_h3 && rows[0].ever->last == 300);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty

    // Saved and loaded again; the oldest sites past the cap are dropped.
    Registry reloaded;
    reloaded.load_history(sites.history_json());
    assert(reloaded.rows().size() == 2 && !reloaded.rows()[0].session && reloaded.rows()[1].ever->used == Version::http3);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty
    Registry capped;
    capped.load_history(sites.history_json(1));
    assert(capped.rows().size() == 1 && capped.rows()[0].site == "mediafire.com");
    reloaded.load_limits(R"({"mediafire.com":"HTTP/1.1"})");
    assert(reloaded.limit("download1.mediafire.com") == Version::http1_1);
    assert(reloaded.limits_json() == R"({"mediafire.com":"HTTP/1.1"})");
    reloaded.load_history("not json");  // ignored
    assert(reloaded.rows().size() == 2);

    // The global limit (HTTP/3 unless set), and the limits handed to the worker process.
    assert(reloaded.global() == Version::http3);
    reloaded.set_global(Version::http2);
    Registry worker;
    worker.load_worker_limits(reloaded.worker_limits_json());
    assert(worker.global() == Version::http2 && worker.limit("download3.mediafire.com") == Version::http1_1);
    worker.load_worker_limits("{}");
    assert(worker.global() == Version::http3 && !worker.limit("download3.mediafire.com"));
}
