// Search window layout (dialog units), owner direction 2026-12-04: group controls by concern,
// tighten margins and padding, and keep every function the old window had (only Close goes; Esc
// and the title bar close the window). One function places every control for every mode, for
// creation and resizing alike.
#include "search_layout.hpp"
#include <cassert>
#include <initializer_list>
#include <vector>

namespace {
using namespace doujin::search_layout;

bool overlaps(const Box& a, const Box& b) {
    return !(a.right <= b.left || b.right <= a.left || a.bottom <= b.top || b.bottom <= a.top);
}

void no_overlaps(const Boxes& b, std::initializer_list<Slot> shown) {
    const std::vector<Slot> slots(shown);
    for (std::size_t i = 0; i < slots.size(); ++i) {
        const auto& box = b[slots[i]];
        assert(box.left >= 0 && box.top >= 0 && box.right >= box.left && box.bottom >= box.top);
        for (std::size_t j = i + 1; j < slots.size(); ++j) assert(!overlaps(box, b[slots[j]]));
    }
}
}  // namespace

int main() {
    constexpr int w = 456, h = 364;
    const auto q = place(w, h, {Mode::search, true, 50});
    // Compact metrics: 6-unit margins, 14-unit rows, 3 units between rows.
    assert(q[back].left == 6 && q[back].top == 6 && q[back].bottom - q[back].top == 14);
    assert(q[index].right == w - 6);
    // Row 1: navigation, then the three views together, Index status at the far right.
    for (const auto slot : {forward, search_view, month, all_time, index}) assert(q[slot].top == q[back].top);
    assert(q[forward].left == q[back].right + 4 && q[month].left == q[search_view].right + 4);
    assert(q[all_time].left == q[month].right + 4 && q[search_view].left > q[forward].right + 4);
    // Row 2: the query with its page count and Go right after it.
    assert(q[query].top == q[back].bottom + 3 && q[pages].top == q[query].top && q[go].top == q[query].top);
    assert(q[go].right == w - 6 && q[pages].right + 4 == q[go].left && q[pages_label].right + 4 == q[pages].left);
    assert(q[query].left == q[query_label].right + 4 && q[query].right + 6 == q[pages_label].left);
    // Row 3: filters on the left, Refresh cached pages (a fetching option) at the right.
    assert(q[sort].top == q[query].bottom + 3 && q[refresh].right == w - 6 && q[refresh].top == q[sort].top);
    assert(q[tag_clear].left == q[tag_filter].right + 2 && q[format_clear].left == q[format_filter].right + 2);
    // Row 4: the results header carries what acts on results: Ready to drag, Open release, the views.
    assert(q[results_label].top == q[sort].bottom + 3 + 2);
    assert(q[art_view].right == w - 6 && q[list_view].right + 4 == q[art_view].left);
    assert(q[release].right + 8 == q[list_view].left);
    // Play now and Add to current playlist sit with Open release (owner decision 2026-12-04).
    assert(q[add_to_playlist].right + 4 == q[release].left && q[play_now].right + 4 == q[add_to_playlist].left);
    assert(q[ready_filter].right + 8 == q[play_now].left && q[results_label].right <= q[ready_filter].left);
    assert(q[results].top == q[list_view].bottom + 3 && q[results].left == 6 && q[results].right == w - 6);
    // Activity: its header with Stop, then the log down to the margin. The header is the panel's
    // toggle (owner decision 2026-12-04: hidden by default, collapsible, with an activity light in
    // words): a full row, wide enough for "Indexing activity" and its state.
    assert(q[stop].right == w - 6 && q[stop].top == q[activity_label].top && q[stop].bottom == q[activity_label].bottom);
    assert(q[activity_label].left == 6 && q[activity_label].right - q[activity_label].left >= 140);
    assert(q[results].bottom + 3 == q[stop].top && q[log].top == q[stop].bottom + 3 && q[log].bottom == h - 6);
    assert(q[log].bottom - q[log].top == 50);
    no_overlaps(q, {back, forward, search_view, month, all_time, index, query_label, query, pages_label, pages, go,
                    sort_label, sort, tag_filter, tag_clear, format_filter, format_clear, refresh, results_label,
                    ready_filter, play_now, add_to_playlist, release, list_view, art_view, results, activity_label, stop, log});

    // Charts (This Month / All Time) need no query row: everything below moves up one row.
    const auto c = place(w, h, {Mode::charts, true, 50});
    assert(c[sort].top == q[query].top && c[results].top == q[results].top - 17);
    assert(c[results].bottom == q[results].bottom);
    no_overlaps(c, {back, forward, search_view, month, all_time, index, sort_label, sort, tag_filter, tag_clear,
                    format_filter, format_clear, refresh, results_label, ready_filter, play_now, add_to_playlist, release, list_view, art_view,
                    results, activity_label, stop, log});

    // Index status: the idle backfill row in the query row, its layers in the filter row, coverage
    // in the results header, the report where the results were.
    const auto i = place(w, h, {Mode::index, true, 50});
    assert(i[idle_label].top == q[query_label].top && i[idle].top == q[go].top && i[idle].right == w - 6);
    for (int layer = 0; layer < layers; ++layer) {
        const auto slot = static_cast<Slot>(first_layer_slot + layer);
        assert(i[slot].top == q[sort].top && i[slot].right <= w - 6);
        if (layer) assert(i[slot].left == i[slot - 1].right);
    }
    assert(i[coverage_label].top == q[results_label].top && i[index_contents].top == q[results].top);
    no_overlaps(i, {back, forward, search_view, month, all_time, index, idle_label, idle, layer_0, layer_1, layer_2,
                    layer_3, layer_4, layer_5, coverage_label, index_contents, activity_label, stop, log});

    // Activity closed: the results take its room; Stop stays reachable on its header row.
    const auto closed = place(w, h, {Mode::search, false, 50});
    assert(closed[stop].bottom == h - 6 && closed[results].bottom + 3 == closed[stop].top);
    assert(closed[log].bottom == closed[log].top);

    // Wider and taller: the query box, results and log grow; right-hand buttons move with the edge.
    const auto big = place(w + 100, h + 80, {Mode::search, true, 50});
    assert(big[query].right - q[query].right == 100 && big[results].right - q[results].right == 100);
    assert(big[go].left - q[go].left == 100 && big[art_view].left - q[art_view].left == 100);
    assert(big[results].bottom - q[results].bottom == 80 && big[log].bottom - big[log].top == 50);
    assert(big[back].left == q[back].left && big[sort].left == q[sort].left);
    // The smallest window the dialog allows (400 x 314) still lays out with nothing overlapping.
    const auto small = place(400, 314, {Mode::search, true, 50});
    no_overlaps(small, {back, forward, search_view, month, all_time, index, query_label, query, pages_label, pages,
                        go, sort_label, sort, tag_filter, tag_clear, format_filter, format_clear, refresh,
                        results_label, ready_filter, play_now, add_to_playlist, release, list_view, art_view, results, activity_label, stop, log});
    assert(small[results].bottom > small[results].top);
}
