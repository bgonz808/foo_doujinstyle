// Covers fit their tile (owner, 2026-12-05: the artwork looks low quality "because of how we
// decode"): the decoder stretched every cover to a square and refused anything over 1024 px, so
// non-square covers were distorted and full-size covers never showed. A cover now keeps its shape,
// centred in the tile, and only absurd sizes (hostile files) are refused.
#include "cover_fit.hpp"
#include <cassert>

int main() {
    using doujin::cover_fit::fit;
    using doujin::cover_fit::Placement;
    const auto same = [](Placement a, Placement b) {
        return a.x == b.x && a.y == b.y && a.width == b.width && a.height == b.height;
    };
    assert(same(fit(240, 240, 128), {0, 0, 128, 128}));     // square: fills the tile
    assert(same(fit(172, 240, 128), {18, 0, 92, 128}));     // portrait: centred across
    assert(same(fit(4000, 1000, 100), {0, 37, 100, 25}));   // wide: centred down
    assert(same(fit(1500, 1499, 200), {0, 0, 200, 200}));   // a pixel short of square rounds to fill
    assert(same(fit(400, 400, 600), {0, 0, 600, 600}));     // enlarged when the tile is bigger
    assert(same(fit(0, 240, 128), {0, 0, 0, 0}));           // nothing to place

    // Full covers (1500 px and more) are accepted; hostile dimensions are not.
    assert(doujin::cover_fit::acceptable(1500, 1499));
    assert(doujin::cover_fit::acceptable(6000, 6000));
    assert(!doujin::cover_fit::acceptable(20000, 100));
    assert(!doujin::cover_fit::acceptable(0, 100));
}
