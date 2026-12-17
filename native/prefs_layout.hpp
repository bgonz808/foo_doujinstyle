#pragma once
// DoujinStyle preferences page layout in dialog units, with foobar2000-like compact metrics:
// per location one title line, a tight break, then one row [path][Browse...][folder icon];
// then the tracks hint; the Catalog Number source order row; the index-status row with HTTP versions…
// and the Bangumi option beside it; and the session statistics: title and summary, filters, histogram. One
// function places every control, for creation and for resizing alike.
#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace doujin::prefs_layout {

struct Box {
    int left, top, right, bottom;
};

enum Slot : int {
    catalog_title, catalog_path, catalog_browse, catalog_open,
    tracks_title, tracks_path, tracks_browse, tracks_open, tracks_hint,
    order_title, order_edit, index_status, http_versions, bangumi,
    // Session statistics (owner request 2026-12-04): title and summary on one line, a row of
    // filters, then the time histogram.
    stats_title, stats_summary, stats_kind, stats_host, stats_storage, stats_format, stats_window, stats_plot,
    slot_count
};

inline constexpr int margin = 7, top_margin = 3, title_height = 8, tight = 2, row_height = 14, section_gap = 3,
                     related_gap = 4, browse_width = 40, icon_width = 16, status_width = 60,
                     check_height = 10, min_path_width = 80, stats_title_width = 72, host_width = 48,
                     storage_width = 54, format_width = 50, window_width = 44, plot_gap = 2, bottom_margin = 2,
                     filter_height = 12,  // the statistics filters, in a smaller font
                     label_width = 30;

inline std::array<Box, slot_count> place(int width, int height) {
    std::array<Box, slot_count> b{};
    const int least = margin + min_path_width + related_gap + browse_width + related_gap + icon_width + margin;
    const int right = std::max(width, least) - margin;
    int y = top_margin;
    const auto location = [&](Slot title, Slot path, Slot browse, Slot open) {
        b[title] = {margin, y, right, y + title_height};
        y += title_height + tight;
        b[open] = {right - icon_width, y, right, y + row_height};
        b[browse] = {b[open].left - related_gap - browse_width, y, b[open].left - related_gap, y + row_height};
        b[path] = {margin, y, b[browse].left - related_gap, y + row_height};
        y += row_height;
    };
    location(catalog_title, catalog_path, catalog_browse, catalog_open);
    y += section_gap;
    location(tracks_title, tracks_path, tracks_browse, tracks_open);
    b[tracks_hint] = {margin, y + tight, right, y + tight + title_height};
    y += tight + title_height + section_gap;
    b[order_title] = {margin, y, right, y + title_height};
    y += title_height + tight;
    b[order_edit] = {margin, y, right, y + row_height};
    y += row_height + section_gap;
    b[index_status] = {margin, y, margin + status_width, y + row_height};
    b[http_versions] = {b[index_status].right + related_gap, y, b[index_status].right + related_gap + status_width, y + row_height};
    const int check_top = y + (row_height - check_height) / 2;
    b[bangumi] = {b[http_versions].right + related_gap, check_top, std::max(right, b[http_versions].right + related_gap),
                  check_top + check_height};
    y += row_height + section_gap;
    b[stats_title] = {margin, y, margin + stats_title_width, y + title_height};
    b[stats_summary] = {b[stats_title].right + related_gap, y, right, y + title_height};
    y += title_height + tight;
    b[stats_window] = {right - window_width, y, right, y + filter_height};
    const auto before = [&](Slot slot, Slot next, int slot_width) {
        b[slot] = {b[next].left - related_gap - slot_width, y, b[next].left - related_gap, y + filter_height};
    };
    before(stats_format, stats_window, format_width);
    before(stats_storage, stats_format, storage_width);
    before(stats_host, stats_storage, host_width);
    b[stats_kind] = {margin, y, std::max(margin, b[stats_host].left - related_gap), y + filter_height};
    y += filter_height + plot_gap;
    b[stats_plot] = {margin, y, right, std::max(y, height - bottom_margin)};
    return b;
}

// A list entry's marks: nothing recorded under it, or its count grew since the last look.
struct EntryMark {
    bool empty = false, grew = false;
};

// Marks for a list's entries from their counts at the last look and now (no value: an entry that is not counted).
inline std::vector<EntryMark> mark_entries(std::span<const std::optional<std::uint64_t>> before,
                                           std::span<const std::optional<std::uint64_t>> now) {
    std::vector<EntryMark> marks(now.size());
    for (std::size_t index = 0; index < now.size(); ++index) {
        const auto count = now[index];
        if (!count) continue;
        const auto was = index < before.size() ? before[index] : std::nullopt;
        marks[index] = {*count == 0, was && *count > *was};
    }
    return marks;
}

// One colour channel `percent` of the way from `from` to `to`.
inline int blend(int from, int to, int percent) { return from + (to - from) * percent / 100; }

}  // namespace doujin::prefs_layout
