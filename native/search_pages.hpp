#pragma once

// search_page_limit is a safety stop only (5,000 results).
#include <cstddef>

namespace doujin::discovery {
inline constexpr std::size_t search_page_limit = 250;

inline bool valid_page_count(int pages) {
    return pages == 1 || pages == 5 || pages == 20 || pages == static_cast<int>(search_page_limit);
}
}  // namespace doujin::discovery
