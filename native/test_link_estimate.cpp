// Per-host link estimates (first byte, throughput) and the read windows sized from them.
#include "link_estimate.hpp"
#include <cassert>
#include <cmath>
#include "units.hpp"

namespace {
bool near(double a, double b) { return std::fabs(a - b) <= 1e-6 * std::max(1.0, std::fabs(b)); }
}  // namespace

int main() {
    using doujin::link::Estimate;
    using doujin::link::Policy;
    using doujin::link::window;
    constexpr std::uint64_t kib = 1024, mib = 1024 * kib;

    Estimate fresh;
    assert(!fresh.throughput(true) && !fresh.first_byte(true) && !window(fresh, true, Policy{}));

    // First byte is kept apart for new and reused connections; small transfers do not set throughput.
    Estimate fast;
    fast.record({true, 0.200, 0.100, 1 * mib});
    fast.record({false, 0.050, 0.010, 16 * kib});
    assert(near(fast.first_byte(true).value_or(-1.0), 0.200) && near(fast.first_byte(false).value_or(-1.0), 0.050));
    assert(near(fast.throughput(true).value_or(-1.0), 1.0 * mib / 0.100));
    // A new connection ramps up (TCP slow start): cold and warm throughput are kept apart.
    fast.record({false, 0.050, 0.025, 1 * mib});
    assert(near(fast.throughput(false).value_or(-1.0), 1.0 * mib / 0.025) && near(fast.throughput(true).value_or(-1.0), 1.0 * mib / 0.100));
    // Decaying average with the default weight.
    fast.record({true, 0.400, 0.100, 1 * mib});
    assert(near(fast.first_byte(true).value_or(-1.0), 0.200 + Estimate::default_weight * (0.400 - 0.200)));

    // Fast host: setup share and target time both allow more than the maximum.
    Estimate gigabit;
    gigabit.record({true, 0.200, 0.100, 1 * mib});
    assert(window(gigabit, true, Policy{}).value_or(0) == Policy{}.maximum);

    // Throttled host: large enough that setup is a fifth of the request, within the target time.
    Estimate throttled;
    throttled.record({true, 0.300, 1.0, 200 * kib});
    assert(window(throttled, true, Policy{}).value_or(0) == 4 * 0.300 * 200 * kib);
    // A reused connection's shorter first byte allows a smaller window.
    throttled.record({false, 0.050, 1.0, 200 * kib});
    assert(window(throttled, false, Policy{}).value_or(0) < window(throttled, true, Policy{}).value_or(0));

    // Very slow host: the target time wins over the setup share, never below the minimum.
    Estimate slow;
    slow.record({true, 0.500, 1.0, 80 * kib});
    Policy playback;
    playback.target_seconds = 1.5;
    assert(window(slow, true, playback).value_or(0) == static_cast<std::uint64_t>(1.5 * 80 * kib));
    Estimate crawling;
    crawling.record({true, 0.500, 2.0, 64 * kib});
    assert(window(crawling, true, playback).value_or(0) == playback.minimum);

    // Hosts are kept apart.
    doujin::link::Registry hosts;
    hosts.record("MediaFire", {true, 0.2, 0.1, 1 * mib});
    assert(hosts.estimate("MediaFire").throughput(true) && !hosts.estimate("MEGA").throughput(true));
    // Without a warm figure yet, a reused request is sized from the cold one.
    assert(window(hosts.estimate("MediaFire"), false, Policy{}));

    {
        // A start or seek read reaches past what was asked by what arrives faster than another round
        // trip would take, and ends on a cache block boundary.
        constexpr std::uint64_t block = units::kibi{256}, maximum = 2 * mib;
        const Estimate unknown;
        assert(reach(unknown, true, 1000, 38575, block, maximum) == block - 1000);  // to the block's end
        // What the link explains of a start: each request's wait for its first byte, and the bytes at its rate.
        assert(!explained_seconds(unknown, true, 3, 1000));
        Estimate known(1.0);
        known.record({true, 0.8, 1.0, 1000000});    // a new connection: 0.8 s to the first byte, 1 MB/s
        known.record({false, 0.2, 0.5, 1000000});   // an open one: 0.2 s, 2 MB/s
        const auto near = [](std::optional<double> got, double want) { return got && *got > want - 1e-9 && *got < want + 1e-9; };
        assert(near(explained_seconds(known, true, 0, 0), 0.0));
        assert(near(explained_seconds(known, true, 1, 0), 0.8));
        assert(near(explained_seconds(known, false, 1, 0), 0.2));
        assert(near(explained_seconds(known, true, 3, 500000), 0.8 + 0.2 + 0.2 + 0.5));   // the new connection's rate
        assert(near(explained_seconds(known, false, 2, 1000000), 0.2 + 0.2 + 0.5));
        Estimate only_new(1.0);
        only_new.record({true, 0.8, 1.0, 1000000});
        assert(near(explained_seconds(only_new, false, 2, 0), 1.6));  // nothing known of an open one: the new one's wait
        // What a start needs in hand: audio for the wait until more arrives, with a margin, after its header.
        assert(!runway(unknown, true, 1000, 8000) && !runway(known, true, 0, 8000));
        const auto cold = runway(known, true, 1000, 8000, 0, 0.5);
        assert(cold && near(cold->wait_seconds, 0.8) && cold->bytes == 8000 + 125000 * 13 / 10);
        const auto warm = runway(known, false, 1000, 8000, 0, 0.5);
        assert(warm && near(warm->wait_seconds, 0.2) && warm->bytes == 8000 + 125000 * 7 / 10);
        const auto far = runway(known, false, 1000, 0, 2000000, 0);  // 0.2 s and 1 s for the bytes
        assert(far && far->bytes == 125000 * 12 / 10);
        Estimate mediafire;
        mediafire.record({true, 0.15, 1.0, 1782579});  // 150 ms to the first byte, 1.7 MiB/s
        assert(reach(mediafire, true, 1000, 38575, block, maximum) == 2 * block - 1000);
        Estimate mega;
        mega.record({false, 1.0, 1.0, 10 * mib});  // a second to the first byte, 10 MiB/s
        assert(reach(mega, false, 1000, 38575, block, maximum) == maximum - 1000);  // capped, on a block edge
        assert(reach(mega, false, 1000, 3 * mib, block, maximum) == 3 * mib);       // never less than asked
        assert(reach(mediafire, true, 1000, 38575, block, maximum, 0.0) == block - 1000);  // share 0: block only
    }
    {
        // Which service a server belongs to, learned from the session that sent the request (no name lists): its
        // share page or API is the front end, the servers its content ranges went to are its downloads.
        doujin::link::Origins origins;
        origins.note("MediaFire", "MediaFire", false);
        origins.note("download1588.mediafire.com", "MediaFire", true);
        origins.note("download848.mediafire.com", "MediaFire", true);
        origins.note("files.example.org", "", true);  // a direct link: its own origin
        const auto seen = origins.all();
        assert(seen.at("download1588.mediafire.com").origin == "MediaFire" && seen.at("download1588.mediafire.com").content);
        assert(seen.at("MediaFire").origin == "MediaFire" && !seen.at("MediaFire").content);
        assert(seen.at("files.example.org").origin == "files.example.org");
        assert(origins.origin_of("download848.mediafire.com") == "MediaFire" &&
               origins.origin_of("unseen.example") == "unseen.example");
    }
}
