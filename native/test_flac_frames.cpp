// FLAC frame headers located inside arbitrary byte windows (foundation for CUE track-start
// seek points on SEEKTABLE-less images): sync, coded frame/sample number, block size, CRC-8.
#include "flac_frames.hpp"
#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

namespace {
std::uint8_t crc8(const std::vector<std::uint8_t>& bytes) {
    std::uint8_t crc = 0;
    for (const auto byte : bytes) {
        crc ^= byte;
        for (int i = 0; i < 8; ++i) crc = static_cast<std::uint8_t>((crc & 0x80) ? (crc << 1) ^ 0x07 : crc << 1);
    }
    return crc;
}

// Fixed-blocksize frame header: 4096-sample blocks (code 12), rate/bits from STREAMINFO.
std::vector<std::uint8_t> header(std::uint32_t frame) {
    std::vector<std::uint8_t> h{0xFF, 0xF8, 0xC0, 0x08};
    if (frame < 0x80) {
        h.push_back(static_cast<std::uint8_t>(frame));
    } else if (frame < 0x800) {
        h.push_back(static_cast<std::uint8_t>(0xC0 | (frame >> 6)));
        h.push_back(static_cast<std::uint8_t>(0x80 | (frame & 0x3F)));
    } else {
        h.push_back(static_cast<std::uint8_t>(0xE0 | (frame >> 12)));
        h.push_back(static_cast<std::uint8_t>(0x80 | ((frame >> 6) & 0x3F)));
        h.push_back(static_cast<std::uint8_t>(0x80 | (frame & 0x3F)));
    }
    h.push_back(crc8(h));
    return h;
}
}  // namespace

int main() {
    using doujin::flac::find_frame;
    using doujin::flac::parse_header;
    const doujin::flac::StreamShape shape{4096, 4096};
    for (const std::uint32_t frame : {0u, 5u, 127u, 128u, 2047u, 2048u, 54321u}) {
        const auto h = header(frame);
        const auto parsed = parse_header(h, shape);
        assert(parsed && parsed->first_sample == std::uint64_t{frame} * 4096 && parsed->block_size == 4096);
        assert(parsed->header_bytes == h.size());  // NOLINT(bugprone-unchecked-optional-access): asserted above
    }
    // A corrupted CRC, reserved bit or impossible block size is not a frame.
    auto bad = header(7);
    bad.back() ^= 1;
    assert(!parse_header(bad, shape));
    bad = header(7);
    bad[3] |= 1;  // reserved bit
    bad.back() = 0;
    assert(!parse_header(bad, shape));
    // Find the first real frame after audio-like noise containing a false sync pattern.
    std::vector<std::uint8_t> window{0x12, 0xFF, 0xF8, 0x00, 0x00, 0x99, 0x34};
    const auto real = header(300);
    const auto at = window.size();
    window.insert(window.end(), real.begin(), real.end());
    window.insert(window.end(), {0xAB, 0xCD});
    const auto found = find_frame(window, shape);
    assert(found && found->offset == at && found->header.first_sample == std::uint64_t{300} * 4096);
    // Truncated headers at the window end are not reported.
    const std::vector<std::uint8_t> cut(real.begin(), real.end() - 1);
    assert(!find_frame(cut, shape));
    // Variable-blocksize streams code the sample number directly.
    std::vector<std::uint8_t> variable{0xFF, 0xF9, 0xC0, 0x08, 0xE1, 0x80, 0x80};  // sample 4096
    variable.push_back(crc8(variable));
    const auto sample = parse_header(variable, doujin::flac::StreamShape{1024, 4608});
    assert(sample && sample->first_sample == 4096);
}
