#pragma once

#include <algorithm>
#include <cstddef>
#include <string>
#include <vector>

namespace doujin {

enum class ResultSort { source, title, artist, newest, oldest, ready };

struct ResultFilter {
    ResultSort sort = ResultSort::source;
    std::wstring tag, format;
    bool ready = false;
};

enum class FilterMatch { yes, pending, no };

template<typename Row, typename Compare>
FilterMatch match_result(const Row& row, const ResultFilter& filter, bool loading, Compare compare) {
    bool incomplete = false;
    if (!filter.tag.empty()) {
        if (row.tag_values.empty()) incomplete = true;
        else if (std::none_of(row.tag_values.begin(), row.tag_values.end(), [&](const auto& tag) {
            return compare(tag, filter.tag) == 0;
        })) return FilterMatch::no;
    }
    if (!filter.format.empty()) {
        if (row.format.empty()) incomplete = true;
        else if (compare(row.format, filter.format) != 0) return FilterMatch::no;
    }
    incomplete |= filter.ready && row.tracks.empty();
    if (!incomplete) return FilterMatch::yes;
    return loading ? FilterMatch::pending : FilterMatch::no;
}

struct ResultProjection {
    std::vector<std::size_t> indices;
    std::size_t pending = 0;
};

template<typename Row, typename Compare>
ResultProjection project_results(const std::vector<Row>& rows, const ResultFilter& filter,
                                 bool loading, Compare compare) {
    ResultProjection projection;
    std::vector<std::size_t> pending;
    for (std::size_t index = 0; index < rows.size(); ++index) {
        const auto match = match_result(rows[index], filter, loading, compare);
        if (match == FilterMatch::yes) projection.indices.push_back(index);
        if (match == FilterMatch::pending) pending.push_back(index);
    }
    const auto less = [&](std::size_t left_index, std::size_t right_index) {
        const auto& left = rows[left_index];
        const auto& right = rows[right_index];
        const auto ascending = [&](const auto& a, const auto& b, bool descending = false) {
            if (a.empty() || b.empty()) return b.empty() && !a.empty();
            const auto order = compare(a, b);
            return descending ? order > 0 : order < 0;
        };
        switch (filter.sort) {
        case ResultSort::title: return ascending(left.title, right.title);
        case ResultSort::artist: return ascending(left.artist, right.artist);
        case ResultSort::newest: return ascending(left.date, right.date, true);
        case ResultSort::oldest: return ascending(left.date, right.date);
        case ResultSort::ready: return !left.tracks.empty() && right.tracks.empty();
        case ResultSort::source: return false;
        }
        return false;
    };
    if (filter.sort != ResultSort::source) {
        std::stable_sort(projection.indices.begin(), projection.indices.end(), less);
        std::stable_sort(pending.begin(), pending.end(), less);
    }
    projection.pending = pending.size();
    projection.indices.insert(projection.indices.end(), pending.begin(), pending.end());
    return projection;
}

// Album-art tiles that fill the width, in device pixels: as many columns as fit at the wanted size, the width shared
// out among them. `edge` is a tile's picture, `cell` its column.
struct TileFit {
    int edge = 0, cell = 0, columns = 1;
};
// The wanted size is the zoom's; at the default zoom a short view lowers it, so that two rows show. A tile grows
// with its column in steps, up to half as large again, so that a resize does not redraw every tile at each pixel.
inline TileFit fit_tiles(int width, int height, int dpi, int zoom) {
    const auto px = [dpi](int units) { return (units * dpi + 48) / 96; };
    const int pad = px(26);
    const int wanted = zoom == 100 ? std::clamp(std::min(px(108), height / 2 - px(39)), px(62), px(108)) : px(108) * zoom / 100;
    if (width < wanted + pad) return {std::max(px(32), width - pad), std::max(width, px(32) + pad), 1};
    const int columns = width / (wanted + pad);
    const int cell = width / columns;
    const int grown = std::min(cell - pad, wanted * 3 / 2);
    return {wanted + (grown - wanted) / px(8) * px(8), cell, columns};
}

} // namespace doujin
