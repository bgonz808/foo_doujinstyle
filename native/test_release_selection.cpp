// A selection of playlist items opens a release page only when every item names the same release.
#include "release_selection.hpp"
#include <cassert>

int main() {
    using doujin::common_release;
    assert(common_release({"https://doujinstyle.com/?p=page&type=1&id=10016",
                           "https://doujinstyle.com/?p=page&type=1&id=10016"}) ==
           "https://doujinstyle.com/?p=page&type=1&id=10016");
    assert(common_release({"https://doujinstyle.com/?p=page&type=1&id=10016"}) ==
           "https://doujinstyle.com/?p=page&type=1&id=10016");
    assert(common_release({"https://doujinstyle.com/?p=page&type=1&id=10016",
                           "https://doujinstyle.com/?p=page&type=1&id=19746"}).empty());
    assert(common_release({"https://doujinstyle.com/?p=page&type=1&id=10016", ""}).empty());  // an item of no release
    assert(common_release({}).empty());

    // Each archive member is indexed once, whichever tracks of it were selected (a CUE image's tracks
    // share one member).
    using doujin::MemberKey;
    const auto members = doujin::distinct_members({{"https://a/x.zip", "disc.flac"}, {"https://a/x.zip", "disc.flac"},
                                                   {"https://a/x.zip", "02.flac"}, {"https://b/y.zip", "disc.flac"}});
    assert(members.size() == 3);
    assert(members[0] == (MemberKey{"https://a/x.zip", "disc.flac"}) && members[1] == (MemberKey{"https://a/x.zip", "02.flac"}));
}
