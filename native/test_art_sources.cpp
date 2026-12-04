// Album art order for a track reference, the same shape for every container: art embedded in
// the audio member, then art beside it inside the archive (ZIP directory search; for archives
// without a directory, the cover saved at index time), and only then foobar2000's own fallbacks
// and the DoujinStyle release page (registered separately as the last resort).
#include "art_sources.hpp"
#include <cassert>
#include <vector>

int main() {
    using doujin::art::Container;
    using doujin::art::Kind;
    using doujin::art::Source;
    using doujin::art::sources;
    using V = std::vector<Source>;
    assert((sources(Container::zip, Kind::front) == V{Source::embedded, Source::archive_folder}));
    assert((sources(Container::zip, Kind::back) == V{Source::embedded, Source::archive_folder}));
    // RAR (published member data): embedded art through the member window, no directory search.
    assert((sources(Container::member_data, Kind::front) == V{Source::embedded, Source::indexed_cover}));
    assert((sources(Container::member_data, Kind::disc) == V{Source::embedded}));
    assert((sources(Container::direct, Kind::front) == V{Source::embedded}));
    assert((sources(Container::member_data, Kind::other) == V{Source::embedded}));
}
