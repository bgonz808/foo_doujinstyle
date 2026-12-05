// The statistics chart's shared geometry helpers (chart_geometry.hpp, owner request 2026-12-04):
// axis labels never collide, and a stacked bar keeps a pixel for every non-empty series.
#include "stats_chart.hpp"
#include <cassert>
#include <vector>

int main() {
    using namespace doujin;
    // The copied helpers (chart_geometry.hpp): labels never overlap; a crowd thins from the middle.
    const std::vector<charts::Label> crowd{{0, 20}, {10, 20}, {20, 20}, {100, 20}};
    const auto roomy = charts::place_labels(crowd, 0, 1000, 4);
    assert(roomy[0] && roomy[1] && roomy[2] && roomy[3] && *roomy[0] + 20 + 4 <= *roomy[1]);
    const auto tight = charts::place_labels(crowd, 0, 70, 4);
    assert(tight[0] && tight[3] && (!tight[1] || !tight[2]));
    const std::vector<std::uint64_t> counts{1000, 1, 0, 5};
    const auto parts = charts::split_bar(50, counts);
    assert(parts[0] + parts[1] + parts[2] + parts[3] == 50 && parts[1] >= 1 && parts[2] == 0 && parts[3] >= 1);
}
