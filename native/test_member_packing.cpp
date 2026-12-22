// What each packing of an archive member offers: the one table every reader of members asks.
#include "member_packing.hpp"
#include <cassert>

int main() {
    using namespace doujin::packing;
    const auto* stored = of(0);
    const auto* deflate = of(8);
    assert(stored && stored->kind == Kind::stored && !stored->decoded && stored->exact_ranges);
    assert(deflate && deflate->kind == Kind::deflate && deflate->decoded && !deflate->exact_ranges);
    // A packing with no row is not read: bzip2 (12), LZMA (14), and anything else.
    assert(!of(12) && !of(14) && !of(0x8000));
    // A stored member seeks by exact ranges and needs no restore points; a deflated one has them.
    assert(stored->restore_points == Support::never && deflate->restore_points == Support::yes);
    // Startup limits and the Stats category follow the packing.
    assert(stored->startup == doujin::MemberStorage::stored && deflate->startup == doujin::MemberStorage::compressed);
    assert(stored->stats == doujin::stats::Storage::stored && deflate->stats == doujin::stats::Storage::compressed);
    // Readable now: a stored member always; a decoded one only with its decoder; an unknown packing never.
    assert(readable(0, false) && readable(0, true));
    assert(!readable(8, false) && readable(8, true));
    assert(!readable(12, true));
    // Every row is found by its own method number, and no two rows share one.
    for (const auto& row : table) {
        const auto* found = of(row.zip_method);
        assert(found == &row);
    }
}
