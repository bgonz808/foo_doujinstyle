// DoujinStyle preferences page layout (dialog units). Owner, on the page as of 0.2.0-dev.444:
// apply foobar2000's compact, data-rich style; less padding and margin around buttons and text
// boxes; per location one title line, then a tight break, then [path][Browse...][folder icon].
// The rest of the page is the statistics section.
#include "prefs_layout.hpp"
#include <cassert>

int main() {
    using namespace doujin::prefs_layout;
    const auto b = place(300, 208);

    // foobar2000-like metrics: 7-unit margins, 14-unit control rows, tight title break.
    assert(b[catalog_title].left == 7 && b[catalog_title].top == 7);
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
        assert(b[browse].right - b[browse].left == 50 && b[open].right - b[open].left == 16);
    }
    assert(b[tracks_title].top - b[catalog_path].bottom == 7);

    // Catalog Number source order (moved from Advanced: it changes what the user sees): a title
    // line, a tight break, then a full-width row, above the index-status row.
    assert(b[order_title].top - b[tracks_hint].bottom == 7);
    assert(b[order_edit].top - b[order_title].bottom == 2);
    assert(b[order_edit].left == 7 && b[order_edit].right == 300 - 7);
    assert(b[order_edit].bottom - b[order_edit].top == 14);
    assert(b[index_status].top - b[order_edit].bottom == 7);
    // Nothing overlaps; the settings take well under the old page's height (old: 200 units).
    for (int i = 0; i < slot_count; ++i)
        for (int j = i + 1; j < slot_count; ++j)
            assert(b[i].right <= b[j].left || b[j].right <= b[i].left ||
                   b[i].bottom <= b[j].top || b[j].bottom <= b[i].top);
    assert(b[index_status].bottom <= 124);
    assert(b[bangumi].left > b[index_status].right && b[bangumi].top >= b[index_status].top &&
           b[bangumi].bottom <= b[index_status].bottom);

    // The statistics section takes the rest of the page.
    assert(b[statistics].top > b[index_status].bottom && b[statistics].bottom == 208 - 7);
    assert(b[statistics].left == 7 && b[statistics].right == 300 - 7);

    // Wider pages widen the paths and move the buttons; nothing else changes.
    const auto wide = place(400, 208);
    assert(wide[catalog_path].right - b[catalog_path].right == 100);
    assert(wide[catalog_open].left - b[catalog_open].left == 100);
    assert(wide[index_status].left == b[index_status].left && wide[index_status].right == b[index_status].right);
    // Too narrow: paths keep a usable minimum; a short page gives statistics no room.
    const auto narrow = place(100, 60);
    assert(narrow[catalog_path].right - narrow[catalog_path].left == min_path_width);
    assert(narrow[statistics].bottom >= narrow[statistics].top);
}
