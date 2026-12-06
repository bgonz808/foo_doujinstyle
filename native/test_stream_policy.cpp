// Streamed sequential reads: one long request per sequential reader, kept a bounded lead ahead.
#include "stream_policy.hpp"
#include <cassert>
#include <vector>

int main() {
    using doujin::stream::Settings;
    using doujin::ReadClass;
    constexpr std::uint64_t mib = 1024 * 1024;
    const Settings settings;

    // Only sequential playback or bulk readers stream, once they have read far enough in order.
    assert(!doujin::stream::should_start(settings, ReadClass::streaming, settings.start_after - 1));
    assert(doujin::stream::should_start(settings, ReadClass::streaming, settings.start_after));
    assert(doujin::stream::should_start(settings, ReadClass::bulk, settings.start_after));
    assert(!doujin::stream::should_start(settings, ReadClass::interactive, 100 * mib));
    assert(!doujin::stream::should_start(settings, ReadClass::metadata, 100 * mib));
    Settings off = settings;
    off.enabled = false;
    assert(!doujin::stream::should_start(off, ReadClass::bulk, 100 * mib));

    // Backpressure: reading pauses while the stream is more than the lead ahead of what was consumed.
    assert(!doujin::stream::should_pause(settings, 10 * mib, 10 * mib));
    assert(!doujin::stream::should_pause(settings, 10 * mib + settings.max_lead, 10 * mib));
    assert(doujin::stream::should_pause(settings, 10 * mib + settings.max_lead + 1, 10 * mib));

    // At most max_streams per archive; zero turns streaming off.
    assert(doujin::stream::room_for(settings, settings.max_streams - 1));
    assert(!doujin::stream::room_for(settings, settings.max_streams));
    Settings none = settings;
    none.max_streams = 0;
    assert(!doujin::stream::room_for(none, 0));

    // Received bytes are released once the reader is keep_behind past them.
    assert(!doujin::stream::releasable(settings, 10 * mib, 10 * mib + settings.keep_behind - 1));
    assert(doujin::stream::releasable(settings, 10 * mib, 10 * mib + settings.keep_behind));

    // Readers within one window of the stream's front wait for it; past that they request themselves.
    const auto zone = doujin::stream::wait_zone(20 * mib, 100 * mib, 2 * mib);
    assert(zone.first == 20 * mib && zone.second == 22 * mib - 1);
    const auto near_end = doujin::stream::wait_zone(99 * mib, 100 * mib, 2 * mib);
    assert(near_end.first == 99 * mib && near_end.second == 100 * mib - 1);
    const auto done = doujin::stream::wait_zone(100 * mib, 100 * mib, 2 * mib);
    assert(done.first > done.second);

    // Conversions stream from their first read; playback reads in order first.
    assert(doujin::stream::should_start(settings, ReadClass::bulk, 0));
    assert(!doujin::stream::should_start(settings, ReadClass::streaming, 0));
    Settings warm = settings;
    warm.bulk_at_once = false;
    assert(!doujin::stream::should_start(warm, ReadClass::bulk, 0));

    // A run whose length is known up front (an inflater catching up to a CUE track) streams at
    // once, whatever its class.
    assert(doujin::stream::should_start(settings, ReadClass::interactive, 0, settings.start_after));
    assert(!doujin::stream::should_start(settings, ReadClass::interactive, 0, settings.start_after - 1));
    assert(!doujin::stream::should_start(off, ReadClass::interactive, 0, settings.start_after));

    // A stream ends where another stream began: that reader (the next CUE track) has those bytes.
    const std::vector<std::uint64_t> origins{50 * mib, 10 * mib, 200 * mib};
    assert(doujin::stream::end_before(20 * mib, 100 * mib, origins) == 50 * mib);
    assert(doujin::stream::end_before(60 * mib, 100 * mib, origins) == 100 * mib);
    assert(doujin::stream::end_before(50 * mib, 100 * mib, origins) == 100 * mib);

    // A reader joins a stream that kept the bytes it reads, or will reach them within a window.
    assert(doujin::stream::joins(12 * mib, 10 * mib, 20 * mib, 2 * mib));
    assert(doujin::stream::joins(22 * mib - 1, 10 * mib, 20 * mib, 2 * mib));
    assert(!doujin::stream::joins(22 * mib, 10 * mib, 20 * mib, 2 * mib));
    assert(!doujin::stream::joins(9 * mib, 10 * mib, 20 * mib, 2 * mib));

    // The slowest reader paces a shared stream and decides what is released; no reader, no pace.
    assert(doujin::stream::slowest({30 * mib, 12 * mib, 20 * mib}).value_or(0) == 12 * mib);
    assert(!doujin::stream::slowest({}).has_value());

    // The fastest reader sets the pace; bytes beyond the lead behind the stream's front are let go even
    // when a slow reader has not read them (it then reads for itself).
    assert(doujin::stream::fastest({30 * mib, 12 * mib, 20 * mib}).value_or(0) == 30 * mib);
    assert(!doujin::stream::fastest({}).has_value());
    assert(!doujin::stream::over_budget(settings, 100 * mib - settings.max_lead - settings.keep_behind, 100 * mib));
    assert(doujin::stream::over_budget(settings, 100 * mib - settings.max_lead - settings.keep_behind - 1, 100 * mib));

    // A reader starting ahead of a stream (the next CUE track, read by another converter thread with
    // or without a stream of its own) cuts that stream at its position; a stream already past it is
    // joined instead, and one that ends before it is left alone.
    assert(doujin::stream::cut_before(10 * mib, 100 * mib, 50 * mib).value_or(0) == 50 * mib);
    assert(!doujin::stream::cut_before(60 * mib, 100 * mib, 50 * mib).has_value());
    assert(!doujin::stream::cut_before(10 * mib, 100 * mib, 100 * mib).has_value());

    // A stream whose readers all left waits grace_seconds for a reader to take it over.
    assert(!doujin::stream::grace_over(settings, settings.grace_seconds - 0.1));
    assert(doujin::stream::grace_over(settings, settings.grace_seconds + 0.1));
}
