#pragma once
// How a start or a seek is judged: by its time, and by what it took to get there.
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

namespace doujin::policy {

inline constexpr const char* version = "1";

// The last microsecond of each band but the slowest.
inline constexpr std::array<std::uint64_t, 3> lines_us{1'000'000, 5'000'000, 60'000'000};
inline constexpr std::array<const char*, 4> band_labels{"<=1s", "1-5s", "5-60s", ">60s"};

inline std::size_t band(std::uint64_t us) {
    std::size_t at = 0;
    while (at < lines_us.size() && us > lines_us[at]) ++at;
    return at;
}


// What a start or a seek is judged on, and the judgment: the one place its levels are written. The statistics
// page and every test read the judgment from the statistics file; none of them holds a level of its own.
enum class Level : std::uint8_t { fine, warning, error };
inline constexpr std::array<const char*, 3> level_names{"", "warning", "error"};
struct Measured {
    std::uint64_t us = 0;
    bool reached = true;       // it reached audio, or the place sought
    bool failed = false;
    bool seek = false;
    bool cold = false;         // a start with no session open and nothing known: its link is still to be looked up
    std::uint32_t requests = 0;
    std::uint64_t bytes = 0;   // fetched for it
    std::uint64_t unit = 0;    // the size of what is played (a member; a CUE track's own stretch); 0: not known
    std::optional<std::uint64_t> used = std::nullopt;  // archive bytes read for the start, held already or not; none: not known
};
struct Verdict {
    Level level = Level::fine;
    const char* why = "";      // the rule that gave the level
};

// Time (agreed, #281): a cold start is a warning from 1 s; a warm start and a seek from 0.5 s; all are an error from
// 5 s, and when they fail.
inline constexpr std::uint64_t warm_warning_us = 500'000, cold_warning_us = 1'000'000, error_us = 5'000'000;
// Requests and amounts (proposed, #281). A share counts only above `share_floor`: a tenth of a small track is little.
inline constexpr std::uint32_t start_requests_warning = 8, start_requests_error = 20;
inline constexpr std::uint32_t seek_requests_warning = 3, seek_requests_error = 8;
inline constexpr std::uint64_t share_floor = 1'048'576;
// The amount itself, whatever share it is: a large image hides a large fetch.
inline constexpr std::uint64_t amount_warning = 4 * share_floor, amount_error = 16 * share_floor;
inline constexpr std::uint32_t small_trips_from = 8;  // this many requests or more
inline constexpr std::uint64_t small_trip_warning = 65'536, small_trip_error = 16'384;  // bytes a request, below

inline Verdict judge(const Measured& m) {
    if (m.failed) return {Level::error, "failed"};
    if (!m.reached) return {};  // left before it got there: not judged
    Verdict worst;
    const auto raise = [&](Level level, const char* why) {
        if (level > worst.level) worst = {level, why};
    };
    const bool warm = m.seek || !m.cold;
    if (m.us >= error_us) raise(Level::error, "5 s or more");
    else if (m.us >= (warm ? warm_warning_us : cold_warning_us)) raise(Level::warning, warm ? "0.5 s or more" : "1 s or more");
    // The share is of what the start read itself: what arrived meanwhile for another reader is not its own.
    const auto own = m.used ? std::min(*m.used, m.bytes) : m.bytes;
    if (m.unit && own > share_floor) {
        // Nine tenths or more is the whole of it: named apart, so that whole reads can be counted.
        if (own >= m.unit / 10 * 9) raise(Level::error, "all of it fetched");
        else if (own > m.unit / 2) raise(Level::error, "over half of it fetched");
        else if (own > m.unit / 10) raise(Level::warning, "over a tenth of it fetched");
    }
    if (m.bytes > amount_error) raise(Level::error, "over 16 MiB fetched");
    else if (m.bytes > amount_warning) raise(Level::warning, "over 4 MiB fetched");
    if (m.requests >= (m.seek ? seek_requests_error : start_requests_error)) raise(Level::error, "too many requests");
    else if (m.requests >= (m.seek ? seek_requests_warning : start_requests_warning)) raise(Level::warning, "many requests");
    if (m.requests >= small_trips_from) {
        const auto each = m.bytes / m.requests;
        if (each < small_trip_error) raise(Level::error, "very small requests");
        else if (each < small_trip_warning) raise(Level::warning, "small requests");
    }
    return worst;
}

}  // namespace doujin::policy
