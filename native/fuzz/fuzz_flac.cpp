// libFuzzer: FLAC frame headers, metadata map, frame locator and SEEKTABLE overlay over
// arbitrary member bytes. Any located point must be a frame that contains its target.
#include "flac_seek_points.hpp"
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::span<const std::uint8_t> bytes(data, size);
    (void)doujin::flac::find_frame(bytes, doujin::flac::StreamShape{16, 65535});
    const auto metadata = doujin::flac::parse_metadata(bytes);
    if (!metadata) return 0;
    (void)doujin::flac::parse_seektable(bytes);
    const doujin::flac::ReadAt read = [&](std::uint64_t at, std::size_t n) {
        if (at >= size) return std::vector<std::uint8_t>();
        const auto count = static_cast<std::size_t>(std::min<std::uint64_t>(n, size - at));
        return std::vector<std::uint8_t>(data + at, data + at + count);
    };
    std::vector<doujin::flac::SeekPoint> points;
    for (const std::uint64_t target : {std::uint64_t{0}, metadata->total_samples / 2, metadata->total_samples - 1}) {
        const auto point = doujin::flac::locate(target, *metadata, size, read, 64, 16);
        if (!point) continue;
        if (!(point->sample <= target && target < point->sample + point->frame_samples)) __builtin_trap();
        if (points.empty() || points.back().sample < point->sample) points.push_back(*point);
    }
    // Passive learning over the same bytes in uneven pieces: every learned point is a frame
    // header at its offset with the point's first sample.
    doujin::flac::PassiveLearner learner(*metadata, 1 + size / 7, {metadata->total_samples / 3});
    std::size_t at = 0;
    std::size_t step = 1 + (size ? data[size - 1] : 0);
    while (at < size) {
        const auto n = std::min(step, size - at);
        learner.observe(at, bytes.subspan(at, n));
        at += n;
        step = step * 3 % 4093 + 1;
    }
    for (const auto& learned : learner.points()) {
        const auto offset = metadata->audio_offset + learned.offset;
        if (offset >= size) __builtin_trap();
        const auto header = doujin::flac::parse_header(bytes.subspan(offset), metadata->shape);
        if (!header || header->first_sample != learned.sample) __builtin_trap();
    }
    if (metadata->padding && !points.empty()) {
        const auto overlay = doujin::flac::seektable_overlay(*metadata->padding, points);
        if (overlay && overlay->size() != 4 + metadata->padding->length) __builtin_trap();
    }
    return 0;
}
