#include "archive_range_policy.hpp"
#include "zip_member_cache.hpp"
#include <cassert>

int main() {
    using namespace doujin;
    constexpr std::uint64_t kib = 1024, mib = 1024 * kib;
    assert(deflate_input_window(1, false, false) == 64 * kib);
    assert(deflate_input_window(1, false, true) == 64 * kib);
    assert(deflate_input_window(1, true, false) == 64 * kib);
    assert(deflate_input_window(1, true, true) == 256 * kib);
    assert(deflate_input_window(3 * archive_range_window, false, false) == archive_range_window);
    assert(deflate_input_window(3 * archive_range_window, true, false) == coalesced_range_window);
    assert(deflate_input_window(96 * kib, true, false) == 96 * kib);
    // A lane's compressed input is read in order: windows grow with what the lane has fetched.
    assert(deflate_input_window(1, false, false, 64 * kib) == 64 * kib);
    assert(deflate_input_window(1, false, false, 256 * kib) == 256 * kib);
    assert(deflate_input_window(1, false, false, 64 * archive_range_window) == archive_range_window);
    assert(deflate_input_window(1, true, true, 64 * archive_range_window) == coalesced_range_window);

    // Stored members (RAR/ZIP STORE): exact demand at startup and right after a seek (latency
    // first); once reads stay sequential, request about as much as was read so far (256 KiB
    // minimum), capped at the coalesced window, so a skip wastes at most one window.
    assert(stored_read_ahead(0) == 0);
    assert(stored_read_ahead(64 * kib) == 0);
    assert(stored_read_ahead(128 * kib - 1) == 0);
    assert(stored_read_ahead(128 * kib) == 256 * kib);
    assert(stored_read_ahead(300 * kib) == 300 * kib);
    assert(stored_read_ahead(1536 * kib) == 1536 * kib);
    assert(stored_read_ahead(coalesced_range_window) == coalesced_range_window);
    assert(stored_read_ahead(100 * archive_range_window) == coalesced_range_window);
    // A session for a stored member addressed by published member data (RAR) opens with the
    // member's first window, not the 64 KiB ZIP tail: same size/validator, and it is the header
    // the decoder reads next. 128 KiB: owner console on 447 showed the decoder's next read
    // (its first buffer past a sub-64 KiB FLAC header) as a separate round trip at +64 KiB.
    assert((member_opening_window(154022, 408975157) == std::pair<std::uint64_t, std::uint64_t>{154022, 128 * kib}));
    assert((member_opening_window(10, 100) == std::pair<std::uint64_t, std::uint64_t>{10, 100}));
    assert(!member_opening_window(10, 0));
    // A member decoded in long runs is opened with what its first run needs: all of a small one, 4 MiB and a
    // little of a large one; and each later request is the next run, to the member's end.
    using doujin::decoded_member_window;
    assert((member_opening_window(135, 1390841, true) == std::pair<std::uint64_t, std::uint64_t>{135, 1390841}));
    assert((member_opening_window(135, 30000000, true) == std::pair<std::uint64_t, std::uint64_t>{135, doujin::decoded_run}));
    assert(!member_opening_window(135, 0, true));
    assert(decoded_member_window(30000000, 0) == doujin::decoded_run && decoded_member_window(30000000, 29000000) == 1000000);
    assert(decoded_member_window(100, 100) == 0 && decoded_member_window(100, 200) == 0);
    // The sequential tracker restarts on any non-contiguous read (a seek or a bisection probe).
    StoredReadTracker tracker;
    assert(tracker.read_ahead(0) == 0);
    tracker.consumed(0, 64 * kib);
    assert(tracker.read_ahead(64 * kib) == 0);
    tracker.consumed(64 * kib, 64 * kib);
    assert(tracker.read_ahead(128 * kib) == 256 * kib);
    tracker.consumed(128 * kib, 64 * kib);
    assert(tracker.read_ahead(50 * mib) == 0);  // jumped: startup policy again
    tracker.consumed(50 * mib, 64 * kib);
    assert(tracker.read_ahead(50 * mib + 64 * kib) == 0);

    ZipMemberCache cache(2);
    unsigned calls = 0;
    const auto resolve = [&] {
        ++calls;
        return std::optional(ZipMember{42, 10, 20, 1, 8});
    };
    const auto missing = [&]() -> std::optional<ZipMember> { ++calls; return {}; };
    const ZipLocator locator{"track.flac", 12, 1};
    const ZipLocator changed{"track.flac", 12, 2};
    assert(cache.locate("track.flac", locator, resolve)->offset == 42);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty
    assert(cache.locate("track.flac", locator, missing)->offset == 42);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty
    assert(calls == 1);
    assert(!cache.locate("track.flac", changed, missing));
    assert(!cache.locate("track.flac", changed, missing));
    assert(calls == 3);
    assert(cache.locate("cover.jpg", {}, resolve));
    assert(cache.locate("track.flac", locator, missing));
    assert(cache.locate("other.flac", {}, resolve));
    assert(cache.locate("track.flac", locator, missing));
    assert(!cache.locate("cover.jpg", {}, missing));
    assert(calls == 6);
    ZipMemberCache new_archive;
    assert(!new_archive.locate("track.flac", locator, missing));
    assert(calls == 7);
    const std::string long_name(4097, 'a');
    assert(new_archive.locate(long_name, {}, resolve));
    assert(!new_archive.locate(long_name, {}, missing));
    assert(calls == 9);
}
