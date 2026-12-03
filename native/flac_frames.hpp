#pragma once
// FLAC frame headers inside arbitrary byte windows (RFC 9639 section 9.1). Foundation for
// locating CUE track starts in SEEKTABLE-less images with a few range reads instead of the
// decoder's bisection; not yet used by playback. A candidate is accepted only when its sync,
// reserved bits, block size, coded number and CRC-8 are all valid.
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>

namespace doujin::flac {

struct StreamShape {
    std::uint32_t min_block_size, max_block_size;  // STREAMINFO; equal for fixed-blocksize streams
};

struct FrameHeader {
    std::uint64_t first_sample;
    std::uint32_t block_size;
    std::size_t header_bytes;
};

struct Located {
    std::size_t offset;  // within the searched window
    FrameHeader header;
};

namespace detail {
inline std::uint8_t crc8(std::span<const std::uint8_t> bytes) {
    std::uint8_t crc = 0;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = static_cast<std::uint8_t>((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
    }
    return crc;
}
}  // namespace detail

inline std::optional<FrameHeader> parse_header(std::span<const std::uint8_t> data, const StreamShape& shape) {
    if (data.size() < 6 || data[0] != 0xFF || (data[1] & 0xFE) != 0xF8) return std::nullopt;
    const bool variable = (data[1] & 1) != 0;
    const unsigned block_code = data[2] >> 4, rate_code = data[2] & 0x0F;
    const unsigned channels = data[3] >> 4, bits_code = (data[3] >> 1) & 7;
    if (block_code == 0 || rate_code == 15 || channels > 10 || bits_code == 3 || (data[3] & 1)) return std::nullopt;
    // Coded frame number (fixed) or sample number (variable): UTF-8-like, up to 7 bytes.
    std::size_t at = 4;
    const auto lead = data[at++];
    unsigned extra = 0;
    std::uint64_t number = 0;
    if (lead < 0x80) { number = lead; }
    else if ((lead & 0xE0) == 0xC0) { number = lead & 0x1F; extra = 1; }
    else if ((lead & 0xF0) == 0xE0) { number = lead & 0x0F; extra = 2; }
    else if ((lead & 0xF8) == 0xF0) { number = lead & 0x07; extra = 3; }
    else if ((lead & 0xFC) == 0xF8) { number = lead & 0x03; extra = 4; }
    else if ((lead & 0xFE) == 0xFC) { number = lead & 0x01; extra = 5; }
    else if (lead == 0xFE && variable) { number = 0; extra = 6; }
    else return std::nullopt;
    if (data.size() < at + extra + 1) return std::nullopt;
    for (unsigned i = 0; i < extra; ++i) {
        const auto byte = data[at++];
        if ((byte & 0xC0) != 0x80) return std::nullopt;
        number = (number << 6) | (byte & 0x3F);
    }
    std::uint32_t block_size = 0;
    if (block_code == 1) block_size = 192;
    else if (block_code <= 5) block_size = 576u << (block_code - 2);
    else if (block_code == 6) { if (data.size() <= at) return std::nullopt; block_size = data[at++] + 1u; }
    else if (block_code == 7) {
        if (data.size() <= at + 1) return std::nullopt;
        block_size = ((static_cast<std::uint32_t>(data[at]) << 8) | data[at + 1]) + 1u;
        at += 2;
    } else block_size = 256u << (block_code - 8);
    if (rate_code == 12) at += 1;
    else if (rate_code == 13 || rate_code == 14) at += 2;
    if (data.size() <= at) return std::nullopt;
    if (detail::crc8(data.first(at)) != data[at]) return std::nullopt;
    if (block_size > shape.max_block_size) return std::nullopt;
    const std::uint64_t first = variable ? number : number * shape.max_block_size;
    return FrameHeader{first, block_size, at + 1};
}

// First valid frame header whose complete header lies inside the window.
inline std::optional<Located> find_frame(std::span<const std::uint8_t> window, const StreamShape& shape) {
    for (std::size_t i = 0; i + 1 < window.size(); ++i) {
        if (window[i] != 0xFF || (window[i + 1] & 0xFE) != 0xF8) continue;
        if (const auto header = parse_header(window.subspan(i), shape)) return Located{i, *header};
    }
    return std::nullopt;
}

}  // namespace doujin::flac
