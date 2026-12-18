#pragma once
// What to show while one of the site's addresses is being turned into tracks.
#include <set>
#include <string>
#include <string_view>

namespace doujin {

// From the address and the worker's output so far: how many of the listed releases have tracks. Whole lines only.
inline std::string link_progress(std::string_view address, std::string_view output) {
    std::set<std::string_view> listed, ready;
    for (auto rest = output; !rest.empty();) {
        const auto end = rest.find('\n');
        if (end == rest.npos) break;
        const auto line = rest.substr(0, end);
        rest.remove_prefix(end + 1);
        if (line.empty() || (line.front() != '\x1e' && line.front() != '\x1c')) continue;
        const auto tab = line.find('\t');
        if (tab == line.npos || tab < 2) continue;
        (line.front() == '\x1e' ? listed : ready).insert(line.substr(1, tab - 1));
    }
    for (const auto id : ready) listed.insert(id);
    std::string text(address);
    if (listed.empty()) return text + "  |  reading the page";
    return text + "  |  " + std::to_string(ready.size()) + " of " + std::to_string(listed.size()) +
           (listed.size() == 1 ? " release ready" : " releases ready");
}

}  // namespace doujin
