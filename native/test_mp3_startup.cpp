#include "decoder_io_budget.hpp"
#include <cassert>
#include "units.hpp"

int main() {
    using doujin::DecoderIoBudget;
    constexpr auto start = DecoderIoBudget::byte_limit;
    constexpr auto compressed = DecoderIoBudget::compressed_limit;

    DecoderIoBudget tail_seek;
    assert(tail_seek.allow_read(0, 4096));
    assert(!tail_seek.allow_seek(units::mebi{800}));
    assert(tail_seek.rejected());
    assert(!tail_seek.allow_read(0, 4096));

    DecoderIoBudget sequential;
    assert(sequential.allow_read(0, start - 1024));
    assert(sequential.allow_read(start - 1024, 1024));
    assert(!sequential.allow_read(0, 1));

    DecoderIoBudget compressed_input;
    compressed_input.consumed_compressed(compressed - 1);
    assert(compressed_input.compressed_available() == 1);
    compressed_input.consumed_compressed(1);
    assert(compressed_input.compressed_available() == 0);
    compressed_input.reject();
    assert(compressed_input.rejected());

    DecoderIoBudget playback;
    assert(playback.allow_seek(start - 4096));
    assert(playback.allow_read(start - 4096, 4096));
    playback.finish();
    assert(playback.allow_seek(units::mebi{800}));
    assert(playback.allow_read(units::mebi{800}, start * 2));
    assert(playback.compressed_available() == UINT64_MAX);

    // Sparse head/tail metadata reader (e.g. a tail-moov MP4). The old
    // position ceiling rejects this access even when the tail is inexpensive.
    // This tests policy only, not a real decoder or actual archive cache hit.
    constexpr std::uint64_t tail = 100ull * 1024 * 1024 - 4096;
    DecoderIoBudget legacy_policy;
    assert(!legacy_policy.allow_seek(tail));
    DecoderIoBudget sparse({UINT64_MAX, 8192, units::kibi{128}});
    assert(sparse.allow_read(0, 4096));
    assert(sparse.allow_seek(tail));
    assert(sparse.allow_read(tail, 4096));
    sparse.consumed_compressed(4096);
    assert(sparse.compressed_available() == units::kibi{124});
    assert(!sparse.allow_read(0, 1));
    assert(sparse.rejected());

    // A read ending beyond the representable position must not wrap.
    DecoderIoBudget overflow({UINT64_MAX, 8192, units::kibi{128}});
    assert(!overflow.allow_read(UINT64_MAX - 1, 2));
    DecoderIoBudget overcharge({UINT64_MAX, 8192, 1});
    overcharge.consumed_compressed(2);
    assert(overcharge.compressed_available() == 0);
    assert(overcharge.rejected());
    assert(!overcharge.allow_seek(0));

    // Startup policy for every audio format and every archive member (ZIP STORE, RAR stored,
    // DEFLATE), chosen by how the member is stored, never by content kind. Stored: a far seek
    // is one exact range, so seeks are free and only bytes read count. Compressed: reaching a
    // position costs inflating everything before it, so the position ceiling stays.
    using doujin::MemberStorage;
    constexpr std::uint64_t far = 800ull * 1024 * 1024;
    {
        DecoderIoBudget stored(doujin::startup_limits(MemberStorage::stored));
        assert(stored.allow_read(0, units::kibi{64}));
        assert(stored.allow_seek(far));  // ID3v1 / APE tag / tail moov
        assert(stored.allow_read(far, 128));
        assert(!stored.allow_read(4096, start));  // a whole-member scan
        assert(stored.rejected());
        DecoderIoBudget deflated(doujin::startup_limits(MemberStorage::compressed));
        assert(!deflated.allow_seek(far));
    }
    // A member that costs no more than the allowance can never trip it: no wrapper needed.
    assert(!doujin::startup_budget_needed(MemberStorage::stored, start));
    assert(doujin::startup_budget_needed(MemberStorage::stored, start + 1));
    assert(!doujin::startup_budget_needed(MemberStorage::compressed, compressed));
    assert(doujin::startup_budget_needed(MemberStorage::compressed, compressed + 1));

    // When the budget trips: a sequential stream, then (only if that trips too) the unbounded
    // open every format had before, so bounding never turns a playable track into an error.
    using doujin::StartupMode;
    assert(doujin::next_startup_mode(StartupMode::bounded) == StartupMode::sequential);
    assert(doujin::next_startup_mode(StartupMode::sequential) == StartupMode::unbounded);
    assert(!doujin::next_startup_mode(StartupMode::unbounded));

    // Decoder metadata after first audio runs under a fresh budget: a cheap tail read is
    // allowed, a deep scan is refused (and the metadata query skipped).
    DecoderIoBudget meta(doujin::startup_limits(MemberStorage::stored));
    assert(meta.allow_read(0, start));
    assert(!meta.allow_read(start, 1));
    meta.finish();
    meta.rearm(doujin::startup_limits(MemberStorage::stored));
    assert(!meta.rejected());
    assert(meta.allow_read(far, 128));
    assert(!meta.allow_read(0, start));

    // A decoder that seeks on the sequential stream (which cannot seek): that attempt does not fit it, so it counts
    // as rejected and the ladder goes on to the ordinary open instead of failing the track.
    DecoderIoBudget stream(doujin::startup_limits(MemberStorage::compressed));
    assert(!stream.rejected());
    stream.refuse_stream_seek();
    assert(stream.rejected());
    assert(doujin::next_startup_mode(doujin::StartupMode::sequential) == doujin::StartupMode::unbounded);
}
