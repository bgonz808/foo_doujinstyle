#pragma once
// Search window layout in dialog units (owner direction 2026-12-04): controls grouped by concern,
// compact margins and padding, every function kept (only Close goes: Esc and the title bar close
// the window). Rows: navigation and views; the query with Pages and Go; filters with Refresh cached
// pages; the results header with Ready to drag, Open release and the two views; the results; the
// activity header with Stop; the activity log. Charts (This Month / All Time) have no query row;
// Index status puts idle backfill, its layers, coverage and the report in those rows. One function
// places every control, for creation and resizing alike.
#include <algorithm>
#include <array>

namespace doujin::search_layout {

struct Box {
    int left, top, right, bottom;
};

enum Slot : int {
    back, forward, search_view, month, all_time, index,
    query_label, query, pages_label, pages, go,
    sort_label, sort, tag_filter, tag_clear, format_filter, format_clear, refresh,
    results_label, ready_filter, play_now, add_to_playlist, release, list_view, art_view, results,
    idle_label, idle, layer_0, layer_1, layer_2, layer_3, layer_4, layer_5, coverage_label, index_contents,
    activity_label, stop, log,
    slot_count
};
inline constexpr Slot first_layer_slot = layer_0;
inline constexpr int layers = 6;
using Boxes = std::array<Box, slot_count>;

enum class Mode { search, charts, index };
struct Options {
    Mode mode;
    bool activity_open;
    int activity_height;  // the log's height when open
};

inline constexpr int margin = 6, row = 14, gap = 3, related = 4, group = 8, clear_gap = 2, label_inset = 2,
                     label_height = 11;
inline constexpr std::array<int, layers> layer_widths{66, 68, 62, 67, 42, 66};

inline Boxes place(int width, int height, const Options& options) {
    Boxes b{};
    const int right = width - margin;
    // A run of controls from the left (`left`) or the right edge (`right`) of one row.
    const auto label = [](int left, int top, int w) { return Box{left, top + label_inset, left + w, top + label_inset + label_height}; };
    const auto at = [](int left, int top, int w) { return Box{left, top, left + w, top + row}; };
    const auto before = [](const Box& next, int top, int w, int space) {
        return Box{next.left - space - w, top, next.left - space, top + row};
    };

    // Row 1: navigation; the three views together; Index status at the far right.
    int y = margin;
    b[back] = at(margin, y, 36);
    b[forward] = at(b[back].right + related, y, 44);
    b[search_view] = at(b[forward].right + group, y, 40);
    b[month] = at(b[search_view].right + related, y, 52);
    b[all_time] = at(b[month].right + related, y, 44);
    b[index] = Box{right - 58, y, right, y + row};

    // Row 2: the query (or idle backfill), unless charts are shown.
    y += row + gap;
    const int query_row = y;
    b[go] = Box{right - 40, y, right, y + row};
    b[pages] = before(b[go], y, 56, related);
    b[pages_label] = Box{b[pages].left - related - 24, y + label_inset, b[pages].left - related, y + label_inset + label_height};
    b[query_label] = label(margin, y, 24);
    b[query] = Box{b[query_label].right + related, y, std::max(b[query_label].right + related, b[pages_label].left - 6), y + row};
    b[idle_label] = label(margin, y, 100);
    b[idle] = Box{right - 78, y, right, y + row};
    if (options.mode != Mode::charts) y += row + gap;

    // Row 3: filters (or the idle layers); Refresh cached pages at the right.
    b[sort_label] = label(margin, y, 22);
    b[sort] = at(b[sort_label].right + related, y, 72);
    b[tag_filter] = at(b[sort].right + related, y, 78);
    b[tag_clear] = at(b[tag_filter].right + clear_gap, y, 13);
    b[format_filter] = at(b[tag_clear].right + related, y, 55);
    b[format_clear] = at(b[format_filter].right + clear_gap, y, 13);
    b[refresh] = Box{right - 96, y, right, y + row};
    int layer_left = margin;
    for (int layer = 0; layer < layers; ++layer) {
        b[first_layer_slot + layer] = at(layer_left, y, layer_widths[static_cast<std::size_t>(layer)]);
        layer_left += layer_widths[static_cast<std::size_t>(layer)];
    }
    (void)query_row;

    // Row 4: the results header (or coverage).
    y += row + gap;
    b[art_view] = Box{right - 52, y, right, y + row};
    b[list_view] = before(b[art_view], y, 36, related);
    b[release] = before(b[list_view], y, 58, group);
    b[add_to_playlist] = before(b[release], y, 30, related);  // owner decision 2026-12-04
    b[play_now] = before(b[add_to_playlist], y, 30, related);
    b[ready_filter] = before(b[play_now], y, 66, group);
    b[results_label] = Box{margin, y + label_inset, std::max(margin, b[ready_filter].left - related), y + label_inset + label_height};
    b[coverage_label] = Box{margin, y + label_inset, right, y + label_inset + label_height};

    // From the bottom: the log (when open), the activity header with Stop, then the results above.
    y += row + gap;
    const int bottom = height - margin;
    const int log_height = options.activity_open ? std::max(options.activity_height, 0) : 0;
    b[log] = Box{margin, bottom - log_height, right, bottom};
    const int header = options.activity_open ? b[log].top - gap - row : bottom - row;
    b[stop] = Box{right - 40, header, right, header + row};
    // The header is the panel's toggle (a button, a full row) with its activity light in words.
    b[activity_label] = Box{margin, header, std::min(margin + 150, b[stop].left - related), header + row};
    b[results] = Box{margin, y, right, std::max(y, header - gap)};
    b[index_contents] = b[results];
    return b;
}

}  // namespace doujin::search_layout
