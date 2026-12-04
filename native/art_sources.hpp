#pragma once
// Album art sources for a track reference, in order, for every container. Art embedded in the
// audio member first; then art beside it inside the archive: a ZIP directory search, or for
// archives without a directory (RAR, published member data) the front cover saved at index
// time (no network). foobar2000's own fallbacks and the DoujinStyle release page come after,
// through the separately registered album_art_fallback.
#include <vector>

namespace doujin::art {

enum class Container { direct, zip, member_data };
enum class Kind { front, back, disc, artist, other };
enum class Source { embedded, archive_folder, indexed_cover };

inline std::vector<Source> sources(Container container, Kind kind) {
    std::vector<Source> out{Source::embedded};
    if (container == Container::zip && kind != Kind::other) out.push_back(Source::archive_folder);
    if (container == Container::member_data && kind == Kind::front) out.push_back(Source::indexed_cover);
    return out;
}

}  // namespace doujin::art
