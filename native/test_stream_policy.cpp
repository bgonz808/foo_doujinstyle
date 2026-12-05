// Streamed sequential reads: one long request per sequential reader, kept a bounded lead ahead.
#include "stream_policy.hpp"
#include <cassert>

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

    // A reader that jumps outside the stream (a seek), or goes quiet, ends it.
    using doujin::stream::Stop;
    assert(doujin::stream::stop_reason(settings, 12 * mib, 8 * mib, 20 * mib, 0.5) == Stop::none);
    assert(doujin::stream::stop_reason(settings, 7 * mib, 8 * mib, 20 * mib, 0.5) == Stop::jumped);
    assert(doujin::stream::stop_reason(settings, 20 * mib + settings.max_lead + 1, 8 * mib, 20 * mib, 0.5) == Stop::jumped);
    assert(doujin::stream::stop_reason(settings, 12 * mib, 8 * mib, 20 * mib, settings.idle_seconds + 1) == Stop::idle);
}
