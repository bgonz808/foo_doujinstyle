#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <utility>
#include "units.hpp"

namespace doujin {
inline constexpr std::uint64_t deflate_startup_window = units::kibi{64};
inline constexpr std::uint64_t deflate_sequential_window = units::kibi{256};
inline constexpr std::uint64_t archive_range_window = units::mebi{1};
inline constexpr std::uint64_t coalesced_range_window = 2 * archive_range_window;

// Stored members (RAR/ZIP STORE): request exactly the decoder's demand at startup and right
// after a seek (latency first). Once reads stay sequential, ask for about as much as was read
// so far (256 KiB minimum), capped at the coalesced window: fewer round trips while playback
// flows, and a skip or seek wastes at most one window (memory stays in the span cache bound).
inline std::uint64_t stored_read_ahead(std::uint64_t sequential_bytes) {
    if (sequential_bytes < units::kibi{128}) return 0;
    return std::clamp<std::uint64_t>(sequential_bytes, units::kibi{256}, coalesced_range_window);
}

// Opening request of a session for a stored member addressed by published member data (RAR):
// its first window (at most 64 KiB) instead of the ZIP tail. Any range response carries the
// archive size and validator, and this window is the header the decoder reads next.
// A member decoded in long runs (RAR): its decoder hands nothing on until it has read a run of up to 4 MiB of
// output, or the member's end, so what one run needs is asked for at once and not in growing windows.
inline constexpr std::uint64_t decoded_run = units::mebi{4} + units::kibi{64};
inline std::uint64_t decoded_member_window(std::uint64_t packed, std::uint64_t taken) {
    return taken >= packed ? 0 : std::min(packed - taken, decoded_run);
}

inline std::optional<std::pair<std::uint64_t, std::uint64_t>> member_opening_window(std::uint64_t offset,
                                                                                    std::uint64_t packed, bool decoded = false) {
    if (packed == 0) return std::nullopt;
    return std::pair{offset, decoded ? decoded_member_window(packed, 0) : std::min<std::uint64_t>(packed, units::kibi{128})};
}

// Contiguity tracker for one cursor: any non-contiguous read (seek, bisection probe) restarts it.
class StoredReadTracker {
public:
    std::uint64_t read_ahead(std::uint64_t at) const { return stored_read_ahead(sequential(at)); }
    // Contiguous bytes read so far if `at` continues them, else 0.
    std::uint64_t sequential(std::uint64_t at) const { return at == end_ ? sequential_ : 0; }
    void consumed(std::uint64_t at, std::uint64_t bytes) {
        sequential_ = (at == end_ ? sequential_ : 0) + bytes;
        end_ = at + bytes;
    }

private:
    std::uint64_t end_ = ~std::uint64_t{0};
    std::uint64_t sequential_ = 0;
};

inline std::uint64_t deflate_input_window(std::uint64_t demand, bool playback, bool sequential,
                                          std::uint64_t fetched = 0) {
    const auto minimum = playback && sequential ? deflate_sequential_window : deflate_startup_window;
    const auto maximum = playback ? coalesced_range_window : archive_range_window;
    return std::clamp(std::max(demand, fetched), minimum, maximum);  // fetched: this lane's run so far
}
}
