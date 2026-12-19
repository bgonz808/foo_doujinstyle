#pragma once
// A playlist entry that stands for something not indexed yet.
#include "site_links.hpp"

#include <optional>
#include <string>
#include <string_view>

namespace doujin::entry {

enum class State { waiting, indexing, retry };

inline std::string make(std::string_view) { return {}; }
inline std::string address(std::string_view) { return {}; }
inline std::optional<discovery::SiteLink> read(std::string_view) { return {}; }
inline std::string_view symbol(State) { return {}; }
inline std::string title(State, std::string_view, std::string_view) { return {}; }

}  // namespace doujin::entry
