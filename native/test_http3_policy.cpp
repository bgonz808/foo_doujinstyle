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

    // Archive ranges use HTTP/3 only with hosts that advertised it; other requests unless the host stalled.
    Registry hosts;
    assert(!hosts.allow("download1.example.com", true));
    assert(hosts.allow("download1.example.com", false));
    hosts.advertised("Download1.Example.com");
    assert(hosts.allow("download1.example.com", true));
    assert(hosts.stalled_host("download1.example.com"));
    assert(!hosts.stalled_host("DOWNLOAD1.example.com"));  // reported once
    assert(!hosts.allow("download1.example.com", true));
    assert(!hosts.allow("download1.example.com", false));
    assert(hosts.allow("www.example.com", false));
}
