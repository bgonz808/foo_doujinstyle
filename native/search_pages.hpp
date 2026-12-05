#pragma once

// How many result pages a search fetches (owner decisions 2026-12-05): every page by default - this
// limit is only a safety stop, 5,000 results - or a cap the search window offers: 1, 5 or 20 pages.
#include <cstddef>

namespace doujin::discovery {
inline constexpr std::size_t search_page_limit = 250;

inline bool valid_page_count(int pages) {
    return pages == 1 || pages == 5 || pages == 20 || pages == static_cast<int>(search_page_limit);
}
}  // namespace doujin::discovery
