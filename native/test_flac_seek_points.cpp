// CUE track-start seek points for SEEKTABLE-less FLAC images: metadata map, frame-verified
// location of target samples with few windowed reads, and a same-length SEEKTABLE overlay
// over the PADDING block (audio offsets unchanged).
#include "flac_seek_points.hpp"
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <random>
#include <string>
#include <vector>
#include "units.hpp"

namespace {
std::uint8_t crc8(const std::vector<std::uint8_t>& bytes) {
    std::uint8_t crc = 0;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = static_cast<std::uint8_t>((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
    }
    return crc;
}

std::vector<std::uint8_t> frame_header(std::uint32_t frame) {
    std::vector<std::uint8_t> h{0xFF, 0xF8, 0xC0, 0x08};
    if (frame < 0x80) h.push_back(static_cast<std::uint8_t>(frame));
    else if (frame < 0x800) { h.push_back(static_cast<std::uint8_t>(0xC0 | (frame >> 6))); h.push_back(static_cast<std::uint8_t>(0x80 | (frame & 0x3F))); }
    else { h.push_back(static_cast<std::uint8_t>(0xE0 | (frame >> 12))); h.push_back(static_cast<std::uint8_t>(0x80 | ((frame >> 6) & 0x3F))); h.push_back(static_cast<std::uint8_t>(0x80 | (frame & 0x3F))); }
    h.push_back(crc8(h));
    return h;
}

struct Image {
    std::vector<std::uint8_t> bytes;
    std::vector<std::uint64_t> frame_offsets;  // absolute
};

Image make_image(std::uint32_t frames, std::uint32_t padding) {
    const std::uint64_t samples = std::uint64_t{frames} * 4096;
    Image image;
    auto& b = image.bytes;
    b = {'f', 'L', 'a', 'C', 0x00, 0x00, 0x00, 34};  // STREAMINFO, not last
    const std::uint64_t packed = (std::uint64_t{44100} << 44) | (std::uint64_t{1} << 41) | (std::uint64_t{15} << 36) | samples;
    const std::uint8_t info[34] = {0x10, 0x00, 0x10, 0x00, 0, 0, 0, 0, 0, 0,
        static_cast<std::uint8_t>(packed >> 56), static_cast<std::uint8_t>(packed >> 48), static_cast<std::uint8_t>(packed >> 40),
        static_cast<std::uint8_t>(packed >> 32), static_cast<std::uint8_t>(packed >> 24), static_cast<std::uint8_t>(packed >> 16),
        static_cast<std::uint8_t>(packed >> 8), static_cast<std::uint8_t>(packed)};
    b.insert(b.end(), info, info + 34);
    b.insert(b.end(), {0x81, static_cast<std::uint8_t>(padding >> 16), static_cast<std::uint8_t>(padding >> 8), static_cast<std::uint8_t>(padding)});
    b.insert(b.end(), padding, 0);
    std::mt19937 random(7);
    for (std::uint32_t f = 0; f < frames; ++f) {
        image.frame_offsets.push_back(b.size());
        const auto h = frame_header(f);
        b.insert(b.end(), h.begin(), h.end());
        const auto payload = 900 + random() % 2400;  // variable compressed frame sizes, no 0xFF bytes
        for (std::uint32_t i = 0; i < payload; ++i) b.push_back(static_cast<std::uint8_t>(random() % 0xFF));
    }
    return image;
}
}  // namespace

int main() {
    {
        // Sparse grid points use at most half the seek table; a member of 2 GiB or more must not wrap.
        using doujin::flac::grid_spacing;
        assert(grid_spacing(3'000'000'000u, 100) == 60'000'000u);
        assert(grid_spacing(10'000'000u, 100) == units::mebi{1});
        assert(grid_spacing(10'000'000u, 0) == units::mebi{1});
    }
    using namespace doujin::flac;
    const auto image = make_image(700, 8192);
    const auto metadata = parse_metadata(image.bytes);
    assert(metadata && metadata->sample_rate == 44100 && metadata->total_samples == std::uint64_t{700} * 4096);
    assert(metadata->shape.min_block_size == 4096 && metadata->shape.max_block_size == 4096);
    assert(!metadata->has_seektable && metadata->audio_offset == image.frame_offsets.front());
    assert(metadata->padding && metadata->padding->header_offset == 42 && metadata->padding->length == 8192 && metadata->padding->last);
    assert(!parse_metadata(std::span(image.bytes).first(100)));  // metadata not fully inside the head

    unsigned reads = 0, worst = 0;
    const auto read = [&](std::uint64_t at, std::size_t n) {
        ++reads;
        n = static_cast<std::size_t>(std::min<std::uint64_t>(n, image.bytes.size() - at));
        return std::vector<std::uint8_t>(image.bytes.begin() + static_cast<std::ptrdiff_t>(at),
                                         image.bytes.begin() + static_cast<std::ptrdiff_t>(at + n));
    };
    std::vector<SeekPoint> points;
    for (const std::uint64_t target : {0ull, 4095ull, 4096ull, 1000000ull, 1433599ull, 2867199ull, 123456ull, 2000000ull}) {
        reads = 0;
        const auto point = locate(target, *metadata, image.bytes.size(), read, 16384, 24);
        assert(point && point->sample <= target && target < point->sample + point->frame_samples);
        assert(image.frame_offsets[point->sample / 4096] == metadata->audio_offset + point->offset);
        worst = std::max(worst, reads);
        if (points.empty() || points.back().sample < point->sample) points.push_back(*point);
    }
    assert(worst <= 12);
    assert(!locate(std::uint64_t{700} * 4096, *metadata, image.bytes.size(), read, 16384, 24));  // past the end

    // Overlay: same length as the PADDING block it replaces; audio offsets stay put.
    std::sort(points.begin(), points.end(), [](const auto& a, const auto& b) { return a.sample < b.sample; });
    const auto overlay = seektable_overlay(*metadata->padding, points);
    assert(overlay && overlay->size() == 4 + 8192);
    auto patched = image.bytes;
    std::copy(overlay->begin(), overlay->end(), patched.begin() + 42);
    const auto reparsed = parse_metadata(patched);
    assert(reparsed && reparsed->has_seektable && reparsed->audio_offset == metadata->audio_offset);
    assert(reparsed->padding && reparsed->padding->last && reparsed->padding->length == 8192 - 4 - 18 * points.size());
    const auto table = parse_seektable(patched);
    assert(table == points);
    // Points that do not fit, or are unsorted, are refused.
    assert(!seektable_overlay(Padding{42, 16, true}, points));
    auto unsorted = points;
    std::swap(unsorted.front(), unsorted.back());
    assert(!seektable_overlay(*metadata->padding, unsorted));

    // Known points (e.g. other CUE track starts) bound the search: fewer reads than from scratch.
    unsigned cold = 0, warm = 0;
    for (const std::uint64_t target : {1500000ull, 2500000ull, 600000ull}) {
        reads = 0;
        const auto scratch = locate(target, *metadata, image.bytes.size(), read, 16384, 24);
        cold += reads;
        reads = 0;
        const auto bounded = locate(target, *metadata, image.bytes.size(), read, 16384, 24, points);
        warm += reads;
        assert(scratch && bounded && *scratch == *bounded);
    }
    assert(warm <= cold);  // never worse; the gain on real VBR images is measured on the specimen
    // A target inside an already-known frame needs no read at all.
    reads = 0;
    assert(locate(points[1].sample + 1, *metadata, image.bytes.size(), read, 16384, 24, points) == points[1]);
    assert(reads == 0);

    // Merging learned points: sorted, de-duplicated, capped to what the PADDING block can hold.
    const std::vector<SeekPoint> learned{SeekPoint{std::uint64_t{123} * 4096, image.frame_offsets[123] - metadata->audio_offset, 4096},
                                         points[2]};
    const auto merged = merge_points(points, learned, 1000);
    assert(merged.size() == points.size() + 1 && std::is_sorted(merged.begin(), merged.end(),
           [](const auto& a, const auto& b) { return a.sample < b.sample; }));
    assert(merge_points(merged, {}, 3).size() == 3);
    assert(seektable_capacity(*metadata->padding) == (8192 - 4) / 18);

    // Saved map: binary round trip bound to the stream it describes; anything else is rejected.
    const auto saved = encode_seek_map(*metadata, merged);
    const auto loaded = decode_seek_map(saved, *metadata);
    assert(loaded && *loaded == merged);
    auto other = *metadata;
    other.total_samples += 1;
    assert(!decode_seek_map(saved, other));  // a different stream
    auto corrupt = saved;
    corrupt.back() ^= 0x40;
    assert(!decode_seek_map(corrupt, *metadata) || *decode_seek_map(corrupt, *metadata) != merged);  // NOLINT(bugprone-unchecked-optional-access): the same call is checked on the left
    assert(!decode_seek_map(std::vector<std::uint8_t>(saved.begin(), saved.end() - 1), *metadata));
    assert(!decode_seek_map({}, *metadata));
    // Read without the image head (the catalog has none): the map carries its own stream binding.
    const auto bound = read_seek_map(saved);
    assert(bound && bound->points == merged && bound->meta.sample_rate == metadata->sample_rate &&
           bound->meta.total_samples == metadata->total_samples && bound->meta.audio_offset == metadata->audio_offset &&
           bound->meta.padding && bound->meta.padding->header_offset == metadata->padding->header_offset &&
           bound->meta.padding->length == metadata->padding->length);
    assert(!read_seek_map(corrupt) || read_seek_map(corrupt)->points != merged);  // NOLINT(bugprone-unchecked-optional-access): the same call is checked on the left
    assert(!read_seek_map(std::vector<std::uint8_t>(saved.begin(), saved.end() - 1)) && !read_seek_map({}));

    // Overlay patch over arbitrary read windows (only the intersecting bytes change).
    std::vector<std::uint8_t> window(image.bytes.begin() + 40, image.bytes.begin() + 40 + 100);
    apply_overlay(40, window, 42, *overlay);
    assert(window[0] == image.bytes[40] && window[1] == image.bytes[41]);
    assert(std::equal(window.begin() + 2, window.end(), overlay->begin()));
    std::vector<std::uint8_t> untouched(image.bytes.begin() + 20000, image.bytes.begin() + 20100);
    apply_overlay(20000, untouched, 42, *overlay);
    assert(std::equal(untouched.begin(), untouched.end(), image.bytes.begin() + 20000));

    // Passive learning from bytes playback reads anyway (no extra requests): sparse points about
    // every `spacing` bytes, and the exact frame holding a target sample (the track's end, where
    // the next CUE track starts), so starting that track needs no search read. A frame counts
    // only when a later header continues its samples: a header-shaped byte run inside audio
    // (valid CRC-8) is never learned.
    {
        auto noisy = image;
        const auto forged = frame_header(500);
        std::copy(forged.begin(), forged.end(),
                  noisy.bytes.begin() + static_cast<std::ptrdiff_t>(noisy.frame_offsets[10] + 200));
        const std::uint64_t target = 300ull * 4096 + 17;  // inside frame 300
        constexpr std::uint64_t spacing = units::kibi{64};
        PassiveLearner learner(*metadata, spacing, {target});
        std::uint64_t at = noisy.frame_offsets[5];  // a CUE track start
        const std::uint64_t stop = noisy.frame_offsets[320];
        std::mt19937 chunks(3);
        while (at < stop) {  // uneven sequential reads, as a decoder or buffer makes them
            const auto n = std::min<std::uint64_t>(stop - at, 1000 + chunks() % 30000);
            learner.observe(at, std::span<const std::uint8_t>(noisy.bytes).subspan(at, n));
            at += n;
        }
        const auto observed = learner.points();
        assert(!observed.empty());
        for (const auto& p : observed) {
            assert(p.sample % 4096 == 0 && p.frame_samples == 4096 && p.sample != std::uint64_t{500} * 4096);
            assert(noisy.frame_offsets[p.sample / 4096] == metadata->audio_offset + p.offset);
        }
        assert(std::is_sorted(observed.begin(), observed.end(),
                              [](const auto& a, const auto& b) { return a.sample < b.sample; }));
        reads = 0;
        const auto next = locate(target, *metadata, noisy.bytes.size(), read, 16384, 24, observed);
        assert(next && next->sample == std::uint64_t{300} * 4096 && reads == 0);
        const auto covered = stop - noisy.frame_offsets[5];
        assert(observed.size() + 1 >= covered / spacing && observed.size() <= covered / spacing + 2);

        // Metadata bytes teach nothing; a jump (seek) starts over without inventing frames.
        PassiveLearner head(*metadata, spacing, {});
        head.observe(0, std::span<const std::uint8_t>(image.bytes).first(metadata->audio_offset));
        assert(head.points().empty());
        // Sparse points sit on a fixed grid (the first frame after each multiple of `spacing` from
        // the audio start, only when that boundary was observed), so listens that start in
        // different places learn the same points instead of piling near-duplicates into the map.
        const auto listen = [&](std::uint32_t from, std::uint32_t to) {
            PassiveLearner run(*metadata, spacing, {});
            for (auto f = from; f < to; ++f) {
                const auto first = image.frame_offsets[f];
                const auto last = image.frame_offsets[f + 1];
                run.observe(first, std::span<const std::uint8_t>(image.bytes).subspan(first, last - first));
            }
            return run.points();
        };
        const auto early = listen(20, 200), late = listen(60, 260);
        for (const auto& run : {early, late})
            for (const auto& p : run) {
                const auto grid = p.offset / spacing * spacing;
                const auto index = p.sample / 4096;
                assert(index > 0 && image.frame_offsets[index - 1] - metadata->audio_offset < grid);
            }
        std::vector<SeekPoint> early_overlap, late_overlap;
        for (const auto& p : early) if (p.sample >= late.front().sample) early_overlap.push_back(p);
        for (const auto& p : late) if (p.sample <= early.back().sample) late_overlap.push_back(p);
        assert(!early_overlap.empty() && early_overlap == late_overlap);

        // Per-track average bitrate (owner: every CUE track shows the whole image's 906 kbps; show
        // the image average first, then each track's own once its start and end are resolved).
        // Bytes from the frame holding the first sample to the frame holding the end (or the end of
        // the audio for the last track), over the track's samples, rounded to whole kbps.
        {
            const auto point = [&](std::uint32_t frame) {
                return SeekPoint{std::uint64_t{frame} * 4096, image.frame_offsets[frame] - metadata->audio_offset, 4096};
            };
            const std::vector<SeekPoint> map{point(10), point(20), point(690)};
            const std::uint64_t start = 10ull * 4096 + 17, end = 20ull * 4096 + 5;
            const auto expect = [&](std::uint64_t bytes, std::uint64_t samples) {
                return static_cast<std::uint32_t>((bytes * 8 * 44100 + samples * 500) / (samples * 1000));
            };
            const auto inner = track_bitrate_kbps(map, *metadata, image.bytes.size(), start, end);
            assert(inner && *inner == expect(image.frame_offsets[20] - image.frame_offsets[10], end - start));
            const std::uint64_t last = 690ull * 4096 + 100;
            const auto tail = track_bitrate_kbps(map, *metadata, image.bytes.size(), last, std::nullopt);
            assert(tail && *tail == expect(image.bytes.size() - image.frame_offsets[690], 700ull * 4096 - last));
            assert(!track_bitrate_kbps(map, *metadata, image.bytes.size(), start, 30ull * 4096));  // end unresolved
            assert(!track_bitrate_kbps(map, *metadata, image.bytes.size(), 15ull * 4096, end));    // start unresolved
            assert(!track_bitrate_kbps({}, *metadata, image.bytes.size(), start, end));
        }

        PassiveLearner jumpy(*metadata, spacing, {});
        jumpy.observe(image.frame_offsets[50], std::span<const std::uint8_t>(image.bytes).subspan(image.frame_offsets[50], 100));
        jumpy.observe(image.frame_offsets[400] + 50, std::span<const std::uint8_t>(image.bytes).subspan(image.frame_offsets[400] + 50, 100));
        assert(jumpy.points().empty());
    }
}
