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
#include "units.hpp"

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
// Known points (e.g. other CUE track starts) bound the search; a known frame containing the
// target is returned without any read.
inline std::optional<SeekPoint> locate(std::uint64_t target, const Metadata& m, std::uint64_t member_size,
                                       const ReadAt& read, std::size_t window, unsigned max_reads,
                                       std::span<const SeekPoint> known = {}) {
    if (target >= m.total_samples || member_size <= m.audio_offset || window < 64) return std::nullopt;
    std::uint64_t lo = m.audio_offset, hi = member_size, lo_sample = 0, hi_sample = m.total_samples;
    for (const auto& point : known) {
        const auto at = m.audio_offset + point.offset;
        if (at >= member_size) continue;
        if (point.sample <= target && target < point.sample + point.frame_samples) return point;
        if (point.sample <= target && at + 1 > lo) {
            lo = at + 1;
            lo_sample = point.sample + point.frame_samples;
        } else if (point.sample > target && at < hi) {
            hi = at;
            hi_sample = point.sample;
        }
    }
    if (lo >= hi || lo_sample > hi_sample) return std::nullopt;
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

// How many seek points a SEEKTABLE carved out of this PADDING block can hold.
inline std::size_t seektable_capacity(const Padding& padding) {
    return padding.length < 4 + 18 ? 0 : (padding.length - 4) / 18;
}

// Sparse grid points use at most half the seek table, at least 1 MiB apart.
inline std::uint64_t grid_spacing(std::uint64_t member_size, std::size_t capacity) {
    if (!capacity) return units::mebi{1};
    return std::max<std::uint64_t>(units::mebi{1}, member_size * 2 / capacity);
}

// Union of known and newly learned points: sorted by sample, one per sample, offsets strictly
// increasing (inconsistent entries dropped), evenly thinned to `capacity`.
inline std::vector<SeekPoint> merge_points(std::span<const SeekPoint> existing, std::span<const SeekPoint> added,
                                           std::size_t capacity) {
    std::vector<SeekPoint> all(existing.begin(), existing.end());
    all.insert(all.end(), added.begin(), added.end());
    std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) {
        return a.sample != b.sample ? a.sample < b.sample : a.offset < b.offset;
    });
    std::vector<SeekPoint> merged;
    for (const auto& point : all) {
        if (!merged.empty() && (point.sample == merged.back().sample || point.offset <= merged.back().offset)) continue;
        merged.push_back(point);
    }
    if (capacity == 0) return {};
    if (merged.size() <= capacity) return merged;
    std::vector<SeekPoint> thinned;
    thinned.reserve(capacity);
    for (std::size_t i = 0; i < capacity; ++i)
        thinned.push_back(merged[capacity == 1 ? 0 : i * (merged.size() - 1) / (capacity - 1)]);
    return thinned;
}

// A CUE track's own average bitrate from the image's seek points: bytes from the frame holding its
// first sample to the frame holding its end sample (or the end of the audio for the last track,
// end_sample absent or at the image's end), over its samples, rounded to whole kbps. Accurate to a
// frame. Nullopt while either end is not in the map.
inline std::optional<std::uint32_t> track_bitrate_kbps(std::span<const SeekPoint> points, const Metadata& m,
                                                       std::uint64_t member_size, std::uint64_t start_sample,
                                                       std::optional<std::uint64_t> end_sample) {
    const auto frame_at = [&](std::uint64_t sample) -> std::optional<std::uint64_t> {
        for (const auto& point : points)
            if (point.sample <= sample && sample < point.sample + point.frame_samples)
                return m.audio_offset + point.offset;
        return std::nullopt;
    };
    const auto first = frame_at(start_sample);
    const bool to_end = !end_sample || *end_sample >= m.total_samples;
    const auto last = to_end ? std::optional<std::uint64_t>(member_size) : frame_at(*end_sample);
    const auto stop = to_end ? m.total_samples : *end_sample;
    if (!first || !last || *last <= *first || stop <= start_sample || !m.sample_rate) return std::nullopt;
    const auto bytes = *last - *first, samples = stop - start_sample;
    return static_cast<std::uint32_t>((bytes * 8 * m.sample_rate + samples * 500) / (samples * 1000));
}

// Seek points learned from bytes playback reads anyway (no extra requests): sparse points on a
// fixed grid (the first frame after each multiple of `spacing` from the audio start, learned only
// when that boundary was observed, so every listen learns the same frames), plus the exact frame
// holding each target sample (a CUE track's end, where the next track starts). A frame is accepted only when a later header in the same
// contiguous bytes continues its samples, so a CRC-valid header-shaped run inside audio is never
// learned. Memory is bounded: at most `max_frame` undecided bytes are carried; a jump clears them.
class PassiveLearner {
public:
    static constexpr std::size_t max_frame = units::kibi{128};

    PassiveLearner(const Metadata& m, std::uint64_t spacing, std::vector<std::uint64_t> targets) :
        meta_(m), spacing_(std::max<std::uint64_t>(spacing, 1)), targets_(std::move(targets)),
        next_(m.audio_offset) {}

    // `bytes` are the member's bytes at member offset `at`, as playback read them.
    void observe(std::uint64_t at, std::span<const std::uint8_t> bytes) {
        const auto end = at + bytes.size();
        if (at != run_end_) {  // a new contiguous run (the first bytes, or a seek)
            carry_.clear();
            next_ = grid_at_or_after(std::max<std::uint64_t>(at, meta_.audio_offset));
        }
        run_end_ = end;
        if (end <= meta_.audio_offset) return;
        if (at < meta_.audio_offset) {
            bytes = bytes.subspan(static_cast<std::size_t>(meta_.audio_offset - at));
            at = meta_.audio_offset;
        }
        if (carry_.empty()) {
            if (targets_.empty() && end <= next_) return;  // nothing to learn from these bytes
            carry_at_ = at;
        }
        carry_.insert(carry_.end(), bytes.begin(), bytes.end());
        scan();
    }

    std::vector<SeekPoint> points() const {
        auto out = points_;
        std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.sample < b.sample; });
        out.erase(std::unique(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.sample == b.sample; }),
                  out.end());
        return out;
    }

private:
    void scan() {
        const std::span<const std::uint8_t> buf(carry_);
        std::size_t pos = 0;
        std::optional<std::size_t> undecided;
        while (pos < buf.size()) {
            const auto first = find_frame(buf.subspan(pos), meta_.shape);
            if (!first) break;
            const auto i = pos + first->offset;
            const auto expected = first->header.first_sample + first->header.block_size;
            const auto limit = std::min(buf.size(), i + max_frame);
            std::optional<std::size_t> confirmed;
            for (auto j = i + 1; j < limit;) {
                const auto next = find_frame(buf.subspan(j, limit - j), meta_.shape);
                if (!next) break;
                if (next->header.first_sample == expected) {
                    confirmed = j + next->offset;
                    break;
                }
                j += next->offset + 1;
            }
            if (!confirmed) {
                if (limit == buf.size() && i + max_frame > buf.size()) {
                    undecided = i;  // its successor may arrive with the next bytes
                    break;
                }
                pos = i + 1;
                continue;
            }
            learn(carry_at_ + i, first->header);
            pos = *confirmed;
        }
        // Keep undecided bytes, or the last few (a header may straddle the end).
        const auto tail = buf.size() > 32 ? buf.size() - 32 : 0;
        const auto keep = undecided ? *undecided : std::max(std::min(pos, buf.size()), tail);
        carry_.erase(carry_.begin(), carry_.begin() + static_cast<std::ptrdiff_t>(keep));
        carry_at_ += keep;
    }

    void learn(std::uint64_t at, const FrameHeader& header) {
        if (header.block_size > 0xFFFF) return;
        bool wanted = false;
        std::erase_if(targets_, [&](std::uint64_t target) {
            const bool inside = header.first_sample <= target && target < header.first_sample + header.block_size;
            wanted = wanted || inside;
            return inside;
        });
        if (at >= next_) {
            wanted = true;
            next_ = grid_at_or_after(at + 1);
        }
        if (wanted)
            points_.push_back({header.first_sample, at - meta_.audio_offset, static_cast<std::uint16_t>(header.block_size)});
    }

    std::uint64_t grid_at_or_after(std::uint64_t at) const {
        const auto relative = at - meta_.audio_offset;
        return meta_.audio_offset + (relative + spacing_ - 1) / spacing_ * spacing_;
    }

    Metadata meta_;
    std::uint64_t spacing_;
    std::vector<std::uint64_t> targets_;
    std::uint64_t next_;
    std::vector<std::uint8_t> carry_;
    std::uint64_t carry_at_ = 0;
    std::uint64_t run_end_ = ~std::uint64_t{0};
    std::vector<SeekPoint> points_;
};

namespace detail {
inline std::uint32_t crc32(std::span<const std::uint8_t> bytes) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}
inline constexpr std::uint8_t map_magic[4] = {'D', 'J', 'S', 'K'};
inline constexpr std::size_t map_header = 4 + 1 + 4 + 8 + 8 + 8 + 4 + 2;
}  // namespace detail

// Saved seek map for one member: bound to the stream it was learned from (rate, length, audio
// offset, PADDING location), CRC-protected. Tens of bytes plus 18 per point.
inline std::vector<std::uint8_t> encode_seek_map(const Metadata& m, std::span<const SeekPoint> points) {
    std::vector<std::uint8_t> out(detail::map_magic, detail::map_magic + 4);
    out.push_back(1);
    detail::put(out, m.sample_rate, 4);
    detail::put(out, m.total_samples, 8);
    detail::put(out, m.audio_offset, 8);
    detail::put(out, m.padding ? m.padding->header_offset : 0, 8);
    detail::put(out, m.padding ? m.padding->length : 0, 4);
    detail::put(out, points.size(), 2);
    for (const auto& point : points) {
        detail::put(out, point.sample, 8);
        detail::put(out, point.offset, 8);
        detail::put(out, point.frame_samples, 2);
    }
    detail::put(out, detail::crc32(out), 4);
    return out;
}

// A saved map read on its own, with the stream binding it carries (no image head needed: the
// catalog has none). Its PADDING's last-block flag is not recorded.
struct SavedMap {
    Metadata meta;
    std::vector<SeekPoint> points;
};

inline std::optional<SavedMap> read_seek_map(std::span<const std::uint8_t> data) {
    if (data.size() < detail::map_header + 4 || !std::equal(detail::map_magic, detail::map_magic + 4, data.begin()) ||
        data[4] != 1)
        return std::nullopt;
    const auto body = data.first(data.size() - 4);
    if (detail::crc32(body) != static_cast<std::uint32_t>(detail::be(data, data.size() - 4, 4))) return std::nullopt;
    SavedMap saved;
    saved.meta.sample_rate = static_cast<unsigned>(detail::be(data, 5, 4));
    saved.meta.total_samples = detail::be(data, 9, 8);
    saved.meta.audio_offset = static_cast<std::size_t>(detail::be(data, 17, 8));
    saved.meta.padding = Padding{static_cast<std::size_t>(detail::be(data, 25, 8)),
                                 static_cast<std::uint32_t>(detail::be(data, 33, 4)), false};
    const auto count = detail::be(data, 37, 2);
    if (body.size() != detail::map_header + 18 * count || count > seektable_capacity(*saved.meta.padding))
        return std::nullopt;
    for (std::size_t at = detail::map_header; at < body.size(); at += 18) {
        SeekPoint point{detail::be(data, at, 8), detail::be(data, at + 8, 8), static_cast<std::uint16_t>(detail::be(data, at + 16, 2))};
        if (!saved.points.empty() &&
            (point.sample <= saved.points.back().sample || point.offset <= saved.points.back().offset))
            return std::nullopt;
        saved.points.push_back(point);
    }
    return saved;
}

inline std::optional<std::vector<SeekPoint>> decode_seek_map(std::span<const std::uint8_t> data, const Metadata& m) {
    auto saved = read_seek_map(data);
    if (!saved || !m.padding || saved->meta.sample_rate != m.sample_rate ||
        saved->meta.total_samples != m.total_samples || saved->meta.audio_offset != m.audio_offset ||
        saved->meta.padding->header_offset != m.padding->header_offset ||  // NOLINT(bugprone-unchecked-optional-access): read_seek_map sets padding
        saved->meta.padding->length != m.padding->length)  // NOLINT(bugprone-unchecked-optional-access): read_seek_map sets padding
        return std::nullopt;
    return std::move(saved->points);
}

// Patch the bytes of `buffer` (member bytes starting at `at`) that fall inside the overlay.
inline void apply_overlay(std::uint64_t at, std::span<std::uint8_t> buffer, std::uint64_t overlay_at,
                          std::span<const std::uint8_t> overlay) {
    const auto begin = std::max(at, overlay_at);
    const auto end = std::min(at + buffer.size(), overlay_at + overlay.size());
    if (begin >= end) return;
    std::copy(overlay.begin() + static_cast<std::ptrdiff_t>(begin - overlay_at),
              overlay.begin() + static_cast<std::ptrdiff_t>(end - overlay_at),
              buffer.begin() + static_cast<std::ptrdiff_t>(begin - at));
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
