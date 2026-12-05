#pragma once

// Chart geometry, as numbers only (nothing draws here). TEMPORARY COPY of place_labels and
// split_bar from foo_out_chromecast src/core/charts/chart_geometry.cpp (MIT, Copyright (c) 2026
// Robert J Gonzales), adapted to a header. Owner plan (2026-12-04): these move to a shared FB2K
// helpers repository; then this copy is replaced by it. Keep changes small and marked.
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <numeric>
#include <optional>
#include <span>
#include <vector>

namespace doujin::charts {

// A label wanted centred on a tick.
struct Label {
    int tick = 0;   // where its tick is, in pixels
    int width = 0;  // how wide its text is
};

namespace detail {
// Labels side by side, placed as one: as near as it can be to where its members want to be.
struct Block {
    double wanted = 0.0;  // the sum, over its members, of the block start each would like
    int members = 0;
    int width = 0;
    int start = 0;
};

inline int settle(const Block& block, int left, int right) {
    const auto mean = static_cast<int>(std::lround(block.wanted / block.members));
    return std::clamp(mean, left, std::max(right - block.width, left));
}

// The starts of `shown` (indices into `labels`, in the ticks' order), if they fit.
inline std::optional<std::vector<int>> spread(std::span<const Label> labels, std::span<const std::size_t> shown,
                                              int left, int right, int gap) {
    std::vector<Block> blocks;
    blocks.reserve(shown.size());
    for (const std::size_t index : shown) {
        const Label& label = labels[index];
        Block block{static_cast<double>(label.tick) - static_cast<double>(label.width) * 0.5, 1, label.width, 0};
        block.start = settle(block, left, right);
        // Into the block before it for as long as the two would touch: then placed as one.
        while (!blocks.empty() && blocks.back().start + blocks.back().width + gap > block.start) {
            const Block& before = blocks.back();
            const int shift = before.width + gap;
            block = Block{before.wanted + block.wanted - static_cast<double>(block.members) * shift,
                          before.members + block.members, shift + block.width, 0};
            block.start = settle(block, left, right);
            blocks.pop_back();
        }
        if (block.width > right - left) return std::nullopt;
        blocks.push_back(block);
    }
    std::vector<int> starts;
    starts.reserve(shown.size());
    std::size_t next = 0;
    for (const Block& block : blocks) {
        int at = block.start;
        for (int member = 0; member < block.members; ++member) {
            starts.push_back(at);
            at += labels[shown[next]].width + gap;
            ++next;
        }
    }
    return starts;
}

// Which of `shown` to leave out: not an end; the one whose tick is nearest a neighbour's, and of
// several as near, the one nearest the middle. With only the ends left, the last.
inline std::size_t one_to_drop(std::span<const Label> labels, std::span<const std::size_t> shown) {
    if (shown.size() <= 2) return shown.size() - 1;
    std::size_t drop = 1;
    int nearest = std::numeric_limits<int>::max();
    std::size_t from_middle = shown.size();
    for (std::size_t place = 1; place + 1 < shown.size(); ++place) {
        const int tick = labels[shown[place]].tick;
        // (Renamed from "near": windows.h defines near as a macro.)
        const int closest = std::min(tick - labels[shown[place - 1]].tick, labels[shown[place + 1]].tick - tick);
        const std::size_t twice = place * 2;
        const std::size_t off = twice > shown.size() - 1 ? twice - (shown.size() - 1) : (shown.size() - 1) - twice;
        if (closest < nearest || (closest == nearest && off < from_middle)) {
            nearest = closest;
            from_middle = off;
            drop = place;
        }
    }
    return drop;
}
}  // namespace detail

// Where each label's text starts, so that none runs into another and all stay within
// [left, right): each as near to centred on its own tick as its neighbours allow, with `gap` pixels
// between two. If they cannot all fit, some get no place (nullopt): of those that are neither the
// first nor the last tick, the one whose tick is nearest a neighbour's goes first.
inline std::vector<std::optional<int>> place_labels(std::span<const Label> labels, int left, int right, int gap) {
    std::vector<std::optional<int>> placed(labels.size());
    std::vector<std::size_t> shown(labels.size());
    std::iota(shown.begin(), shown.end(), std::size_t{0});
    std::ranges::stable_sort(shown, [labels](std::size_t one, std::size_t other) {
        return labels[one].tick < labels[other].tick;
    });
    while (!shown.empty()) {
        if (const auto starts = detail::spread(labels, shown, left, right, std::max(gap, 0))) {
            for (std::size_t place = 0; place < shown.size(); ++place) placed[shown[place]] = (*starts)[place];
            break;
        }
        shown.erase(shown.begin() + static_cast<std::ptrdiff_t>(detail::one_to_drop(labels, shown)));
    }
    return placed;
}

// A bar `height` pixels tall shared among several series (`counts`, the bottom one first): each
// one's part, in pixels, adding up to `height`; a series with any count gets a pixel while there is
// one to give, taken from the largest part.
inline std::vector<int> split_bar(int height, std::span<const std::uint64_t> counts) {
    std::vector<int> parts(counts.size(), 0);
    long double all = 0.0L;
    for (const std::uint64_t count : counts) all += static_cast<long double>(count);
    if (height <= 0 || all <= 0.0L) return parts;
    int given = 0;
    for (std::size_t index = 0; index < counts.size(); ++index) {
        if (counts[index] != 0) {
            const auto share = static_cast<int>((static_cast<long double>(counts[index]) / all) * height);
            parts[index] = std::max(share, 1);
            given += parts[index];
        }
    }
    const auto largest = [&parts] { return std::ranges::max_element(parts); };
    if (given < height) {
        *largest() += height - given;
        return parts;
    }
    while (given > height) {
        const auto most = largest();
        if (*most > 1) {
            --*most;
            --given;
            continue;
        }
        std::size_t least = counts.size();
        for (std::size_t index = 0; index < counts.size(); ++index)
            if (parts[index] != 0 && (least == counts.size() || counts[index] < counts[least])) least = index;
        parts[least] = 0;
        --given;
    }
    return parts;
}
}  // namespace doujin::charts
