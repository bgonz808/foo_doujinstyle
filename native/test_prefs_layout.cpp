// DoujinStyle preferences page layout (dialog units). Owner, on the page as of 0.2.0-dev.444:
// apply foobar2000's compact, data-rich style; less padding and margin around buttons and text
// boxes; per location one title line, then a tight break, then [path][Browse...][folder icon].
// The rest of the page is the statistics section.
#include "prefs_layout.hpp"
#include <cassert>
#include <cstdint>
#include <optional>

int main() {
    using namespace doujin::prefs_layout;
    const auto b = place(300, 208);

    // foobar2000-like metrics: 7-unit side margins, a 3-unit top margin, 14-unit control rows, tight title break;
    // 3-unit gaps between sections (owner 2026-12-07: room for the chart from the margins, not smaller fonts; later
    // the same day: tighter still above the chart, and the chart a little further down).
    assert(b[catalog_title].left == 7 && b[catalog_title].top == 3);
    assert(b[catalog_open].right == 300 - 7);
    for (const auto slot : {catalog_path, catalog_browse, catalog_open, tracks_path, tracks_browse, tracks_open,
                            index_status})
        assert(b[slot].bottom - b[slot].top == 14);
    assert(b[catalog_path].top - b[catalog_title].bottom == 2);
    assert(b[tracks_path].top - b[tracks_title].bottom == 2);

    // One row per location: path flexes, then Browse..., then a square-ish folder icon button.
    for (const auto& [path, browse, open] : {std::array{catalog_path, catalog_browse, catalog_open},
                                             std::array{tracks_path, tracks_browse, tracks_open}}) {
        assert(b[path].top == b[browse].top && b[browse].top == b[open].top);
        assert(b[path].right + 4 == b[browse].left && b[browse].right + 4 == b[open].left);
        assert(b[browse].right - b[browse].left == 40 && b[open].right - b[open].left == 16);
    }
    assert(b[tracks_title].top - b[catalog_path].bottom == 3);

    // Catalog Number source order (moved from Advanced: it changes what the user sees): a title
    // line, a tight break, then a full-width row, above the index-status row.
    assert(b[order_title].top - b[tracks_hint].bottom == 3);
    assert(b[order_edit].top - b[order_title].bottom == 2);
    assert(b[order_edit].left == 7 && b[order_edit].right == 300 - 7);
    assert(b[order_edit].bottom - b[order_edit].top == 14);
    assert(b[index_status].top - b[order_edit].bottom == 3);
    // Nothing overlaps; the settings take well under the old page's height (old: 200 units).
    for (int i = 0; i < slot_count; ++i)
        for (int j = i + 1; j < slot_count; ++j)
            assert(b[i].right <= b[j].left || b[j].right <= b[i].left ||
                   b[i].bottom <= b[j].top || b[j].bottom <= b[i].top);
    assert(b[index_status].bottom <= 113);
    assert(b[bangumi].left > b[index_status].right && b[bangumi].top >= b[index_status].top &&
           b[bangumi].bottom <= b[index_status].bottom);
    // HTTP versions… (owner 2026-12-07): beside Index status…, the same size; the Bangumi option follows.
    assert(b[http_versions].top == b[index_status].top && b[http_versions].bottom == b[index_status].bottom);
    assert(b[http_versions].left == b[index_status].right + 4);
    assert(b[http_versions].right - b[http_versions].left == b[index_status].right - b[index_status].left);
    assert(b[bangumi].left == b[http_versions].right + 4);

    // The statistics section takes the rest of the page (owner request 2026-12-04: time-to-first-
    // audio histograms): a title line whose right side is a one-line summary (also the chart's
    // text), a tight break, one row of filters (what to chart, then host, storage, format,
    // session/recent), and the chart down to the margin.
    assert(b[stats_title].top - b[index_status].bottom == 3 && b[stats_title].left == 7);
    assert(b[stats_title].bottom - b[stats_title].top == 8);
    assert(b[stats_summary].top == b[stats_title].top && b[stats_summary].bottom == b[stats_title].bottom);
    assert(b[stats_summary].left == b[stats_title].right + 4 && b[stats_summary].right == 300 - 7);
    assert(b[stats_kind].top - b[stats_title].bottom == 2);
    const std::array filters{stats_kind, stats_host, stats_storage, stats_format, stats_window};
    for (std::size_t i = 0; i < filters.size(); ++i) {
        assert(b[filters[i]].top == b[stats_kind].top && b[filters[i]].bottom - b[filters[i]].top == 12);  // a smaller font (owner 2026-12-07, a trial)
        if (i) assert(b[filters[i - 1]].right + 4 == b[filters[i]].left);
    }
    assert(b[stats_kind].left == 7 && b[stats_window].right == 300 - 7);
    assert(b[stats_plot].top - b[stats_kind].bottom == 2 && b[stats_plot].left == 7 && b[stats_plot].right == 300 - 7);
    assert(b[stats_plot].bottom == 208 - 2);
    assert(b[stats_plot].bottom - b[stats_plot].top >= 54);  // a chart worth reading at the default size

    // Wider pages widen the paths, the chart and its first filter, and move the buttons.
    const auto wide = place(400, 208);
    assert(wide[catalog_path].right - b[catalog_path].right == 100);
    assert(wide[catalog_open].left - b[catalog_open].left == 100);
    assert(wide[index_status].left == b[index_status].left && wide[index_status].right == b[index_status].right);
    assert(wide[stats_kind].right - b[stats_kind].right == 100 && wide[stats_plot].right - b[stats_plot].right == 100);
    assert(wide[stats_host].right - wide[stats_host].left == b[stats_host].right - b[stats_host].left);
    // Too narrow: paths keep a usable minimum; a short page gives the chart no room, never less.
    const auto narrow = place(100, 60);
    assert(narrow[catalog_path].right - narrow[catalog_path].left == min_path_width);
    assert(narrow[stats_plot].bottom >= narrow[stats_plot].top);

    // A statistics list's entries: one with nothing recorded is dimmed; one whose count grew since the last look
    // is highlighted until the next look. An entry that is not counted (no value) is never dimmed.
    using doujin::prefs_layout::mark_entries;
    const std::optional<std::uint64_t> before[]{0, 5, 9, std::nullopt}, now[]{0, 6, 9, std::nullopt};
    const auto marks = mark_entries(before, now);
    assert(marks.size() == 4);
    assert(marks[0].empty && !marks[0].grew);
    assert(!marks[1].empty && marks[1].grew);
    assert(!marks[2].empty && !marks[2].grew);
    assert(!marks[3].empty && !marks[3].grew);
    // The first look has nothing to compare with: nothing is highlighted.
    const auto first_look = mark_entries({}, now);
    assert(first_look.size() == 4 && first_look[0].empty && !first_look[1].grew);
    // The dimmed ink sits between the text and what is behind it.
    assert(doujin::prefs_layout::blend(0x00, 0xff, 50) == 0x7f || doujin::prefs_layout::blend(0x00, 0xff, 50) == 0x80);
    assert(doujin::prefs_layout::blend(0x20, 0xe0, 0) == 0x20 && doujin::prefs_layout::blend(0x20, 0xe0, 100) == 0xe0);
}
