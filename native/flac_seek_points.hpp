#pragma once
// CUE track-start seek points for SEEKTABLE-less FLAC images (portable; PROPOSAL, not yet wired).
// 1. parse_metadata maps STREAMINFO, an existing SEEKTABLE and the PADDING block from the head.
// 2. locate finds the frame containing a target sample by interpolation search over windowed
//    reads; every candidate is a CRC-8-validated frame header inside the current bracket.
// 3. seektable_overlay builds a SEEKTABLE + shorter PADDING of exactly the PADDING block's
//    length, so presenting it in place of PADDING changes no audio offset.
#include "flac_frames.hpp"
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

namespace doujin::flac {

struct Padding {
    std::size_t header_offset;  // of the 4-byte block header
    std::uint32_t length;       // body bytes
    bool last;                  // last-metadata-block flag
};

struct Metadata {
    StreamShape shape{};
    unsigned sample_rate = 0;
    std::uint64_t total_samples = 0;
    std::size_t audio_offset = 0;  // first byte after the metadata blocks
    bool has_seektable = false;
    std::optional<Padding> padding;
};

struct SeekPoint {
    std::uint64_t sample;   // first sample of the frame
    std::uint64_t offset;   // frame header offset from the first audio frame (SEEKTABLE semantics)
    std::uint16_t frame_samples;
    bool operator==(const SeekPoint&) const = default;
};

namespace detail {
inline std::uint32_t be24(std::span<const std::uint8_t> b, std::size_t at) {
    return (std::uint32_t{b[at]} << 16) | (std::uint32_t{b[at + 1]} << 8) | b[at + 2];
}
inline std::uint64_t be(std::span<const std::uint8_t> b, std::size_t at, unsigned bytes) {
    std::uint64_t value = 0;
    for (unsigned i = 0; i < bytes; ++i) value = (value << 8) | b[at + i];
    return value;
}
inline void put(std::vector<std::uint8_t>& out, std::uint64_t value, unsigned bytes) {
    for (unsigned i = bytes; i-- > 0;) out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
}
}  // namespace detail

// Requires every metadata block to lie inside `head`; nullopt otherwise or when malformed.
inline std::optional<Metadata> parse_metadata(std::span<const std::uint8_t> head) {
    if (head.size() < 42 || head[0] != 'f' || head[1] != 'L' || head[2] != 'a' || head[3] != 'C') return std::nullopt;
    Metadata m;
    std::size_t at = 4;
    for (unsigned block = 0; block < 1024; ++block) {
        if (at + 4 > head.size()) return std::nullopt;
        const bool last = (head[at] & 0x80) != 0;
        const unsigned type = head[at] & 0x7F;
        const auto length = detail::be24(head, at + 1);
        const auto body = at + 4;
        if (type == 127 || body + length > head.size()) return std::nullopt;
        if (block == 0) {
            if (type != 0 || length != 34) return std::nullopt;
            m.shape = {static_cast<std::uint32_t>(detail::be(head, body, 2)), static_cast<std::uint32_t>(detail::be(head, body + 2, 2))};
            m.sample_rate = static_cast<unsigned>(detail::be(head, body + 10, 3) >> 4);
            m.total_samples = detail::be(head, body + 13, 5) & 0xFFFFFFFFFull;
            if (m.shape.min_block_size < 16 || m.shape.max_block_size < m.shape.min_block_size || m.sample_rate == 0)
                return std::nullopt;
        } else if (type == 0) {
            return std::nullopt;
        }
        if (type == 3) m.has_seektable = true;
        if (type == 1 && !m.padding) m.padding = Padding{at, length, last};
        at = body + length;
        if (last) {
            m.audio_offset = at;
            return m;
        }
    }
    return std::nullopt;
}

inline std::vector<SeekPoint> parse_seektable(std::span<const std::uint8_t> head) {
    std::vector<SeekPoint> points;
    if (!parse_metadata(head)) return points;
    std::size_t at = 4;
    while (true) {
        const bool last = (head[at] & 0x80) != 0;
        const unsigned type = head[at] & 0x7F;
        const auto length = detail::be24(head, at + 1);
        if (type == 3) {
            for (std::size_t p = at + 4; p + 18 <= at + 4 + length; p += 18) {
                const auto sample = detail::be(head, p, 8);
                if (sample == ~std::uint64_t{0}) continue;  // placeholder
                points.push_back({sample, detail::be(head, p + 8, 8), static_cast<std::uint16_t>(detail::be(head, p + 16, 2))});
            }
        }
        if (last) break;
        at += 4 + length;
    }
    return points;
}

using ReadAt = std::function<std::vector<std::uint8_t>(std::uint64_t, std::size_t)>;

// Frame containing `target`, or nullopt (past the end, read failure, or max_reads exhausted).
inline std::optional<SeekPoint> locate(std::uint64_t target, const Metadata& m, std::uint64_t member_size,
                                       const ReadAt& read, std::size_t window, unsigned max_reads) {
    if (target >= m.total_samples || member_size <= m.audio_offset || window < 64) return std::nullopt;
    std::uint64_t lo = m.audio_offset, hi = member_size, lo_sample = 0, hi_sample = m.total_samples;
    for (unsigned reads = 0; reads < max_reads && lo < hi; ++reads) {
        std::uint64_t pos = lo;
        std::uint64_t n = window;
        if (hi - lo <= window) {
            n = hi - lo + 32;  // whole bracket plus room for a header that starts inside it
        } else if (hi_sample > lo_sample) {
            const double fraction = static_cast<double>(target - lo_sample) / static_cast<double>(hi_sample - lo_sample);
            pos = lo + static_cast<std::uint64_t>(fraction * static_cast<double>(hi - lo));
            pos = std::min(pos, hi - window);
        }
        n = std::min<std::uint64_t>(n, member_size - pos);
        const auto data = read(pos, static_cast<std::size_t>(n));
        if (data.empty()) return std::nullopt;
        const std::span<const std::uint8_t> span(data);
        std::size_t cursor = 0;
        bool moved = false;
        while (cursor < span.size()) {
            const auto found = find_frame(span.subspan(cursor), m.shape);
            if (!found) break;
            const auto at = pos + cursor + found->offset;
            const auto sample = found->header.first_sample;
            cursor += found->offset + 1;
            if (at < lo || at >= hi || sample < lo_sample || sample > hi_sample) continue;  // outside the bracket
            if (sample <= target && target < sample + found->header.block_size)
                return SeekPoint{sample, at - m.audio_offset, static_cast<std::uint16_t>(found->header.block_size)};
            moved = true;
            if (sample > target) {
                hi = at;
                hi_sample = sample;
                break;
            }
            lo = at + 1;
            lo_sample = sample + found->header.block_size;
        }
        // No frame starts in this window: it lies inside one frame. Widen the next read.
        if (!moved) window = std::min<std::size_t>(window * 2, std::size_t{1} << 20);
    }
    return std::nullopt;
}

// SEEKTABLE + shorter PADDING with exactly 4 + padding.length bytes; nullopt when the points
// do not fit or are not strictly increasing.
inline std::optional<std::vector<std::uint8_t>> seektable_overlay(const Padding& padding,
                                                                   std::span<const SeekPoint> points) {
    if (points.empty()) return std::nullopt;
    const auto table = 18 * static_cast<std::uint64_t>(points.size());
    if (padding.length < table + 4 || table >= (1u << 24)) return std::nullopt;
    for (std::size_t i = 1; i < points.size(); ++i)
        if (points[i].sample <= points[i - 1].sample || points[i].offset <= points[i - 1].offset) return std::nullopt;
    std::vector<std::uint8_t> out;
    out.reserve(4 + padding.length);
    out.push_back(0x03);
    detail::put(out, table, 3);
    for (const auto& point : points) {
        detail::put(out, point.sample, 8);
        detail::put(out, point.offset, 8);
        detail::put(out, point.frame_samples, 2);
    }
    const auto rest = padding.length - table - 4;
    out.push_back(static_cast<std::uint8_t>((padding.last ? 0x80 : 0x00) | 0x01));
    detail::put(out, rest, 3);
    out.insert(out.end(), static_cast<std::size_t>(rest), 0);
    return out;
}

}  // namespace doujin::flac
