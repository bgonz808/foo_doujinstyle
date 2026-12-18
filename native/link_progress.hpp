#pragma once
// What to show while one of the site's addresses is being turned into tracks.
#include <string>
#include <string_view>

namespace doujin {

inline std::string link_progress(std::string_view, std::string_view) { return {}; }

}  // namespace doujin
