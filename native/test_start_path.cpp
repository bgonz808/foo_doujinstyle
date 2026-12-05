// Golden paths (owner decisions 2026-12-05): each start's situation - archived or not, whether its host
// resolves links, a warm archive session, a remembered link, a CUE track that starts mid-image -
// decides exactly which stages it must pass through. A stage that ran but should not have, or was
// skipped but should have run, is a path mismatch: a shortcut that is not one, or a layer bypassed.
// The same table holds for every host and archive format (they differ only in these facts).
#include "start_path.hpp"
#include "start_stats.hpp"
#include <array>
#include <cassert>
#include <cstdint>
#include <string>

namespace {
using doujin::StartSituation;
constexpr std::uint8_t bit(int stage) { return static_cast<std::uint8_t>(1u << stage); }
// Stages by index (start_stats.hpp stage_names): 0 link resolution, 1 archive directory, 2 member
// open, 3 decoder open, 4 decoder initialization, 5 CUE track start, 6 first decode.
constexpr std::uint8_t always = bit(2) | bit(3) | bit(4) | bit(6);
}  // namespace

int main() {
    using doujin::expected_stages;
    // Cold MediaFire or MEGA archive: resolve the link, read the directory, then the rest.
    assert(expected_stages({true, true, false, false, false}) == (always | bit(0) | bit(1)));
    // Warm session: the archive is open already - no link, no directory.
    assert(expected_stages({true, true, true, false, false}) == always);
    // A remembered link stands in for resolution; the directory is still read.
    assert(expected_stages({true, true, false, true, false}) == (always | bit(1)));
    // A CUE track starting mid-image seeks to its start.
    assert(expected_stages({true, true, false, false, true}) == (always | bit(0) | bit(1) | bit(5)));
    // An archive on a host that needs no resolution.
    assert(expected_stages({true, false, false, false, false}) == (always | bit(1)));
    // A plain audio file: only opening and decoding.
    assert(expected_stages({false, false, false, false, false}) == always);

    // Checking an observed start: stages with time ran, zeros were skipped; Other never counts.
    const StartSituation cold{true, true, false, false, false};
    const std::array<std::uint32_t, 8> as_expected{900'000, 300'000, 20, 15'000, 400, 0, 80'000, 5'000};
    assert(doujin::check_path(cold, as_expected).ok());
    // A cold start that never resolved its link: something read the archive around the layer.
    const std::array<std::uint32_t, 8> no_link{0, 300'000, 20, 15'000, 400, 0, 80'000, 5'000};
    const auto bypass = doujin::check_path(cold, no_link);
    assert(!bypass.ok() && bypass.missing == bit(0) && bypass.unexpected == 0);
    assert(doujin::describe(bypass) == "missing Link resolution");
    // A warm start that resolved anyway (the session was not reused after all, or reuse is broken).
    const StartSituation warm{true, true, true, false, false};
    const auto redone = doujin::check_path(warm, as_expected);
    assert(redone.unexpected == (bit(0) | bit(1)) && redone.missing == 0);
    assert(doujin::describe(redone) == "unexpected Link resolution, Archive directory");
    const auto both = doujin::check_path(cold, std::array<std::uint32_t, 8>{0, 300'000, 20, 15'000, 400, 7, 80'000, 0});
    assert(doujin::describe(both) == "missing Link resolution; unexpected CUE track start");
}
