// The Caches page: each cache's memory against its budget, what it holds, and where it lives.
#include "cache_usage.hpp"
#include <cassert>
#include <string_view>

int main() {
    using doujin::CacheSnapshot;
    CacheSnapshot snapshot;
    snapshot.start_bytes = 12'900'000;
    snapshot.start_budget = units::mebi{64};
    snapshot.start_files = 140;
    snapshot.cursor_bytes = units::mebi{3};
    snapshot.cursor_budget = units::mebi{32};
    snapshot.cursor_members = 3;
    snapshot.cursor_sticky = 5;
    snapshot.cursor_grid = 91;
    snapshot.cursor_spacing = {{units::mebi{1}, 2}, {units::mebi{4}, 1}};
    snapshot.chunks_in_use = 64;
    snapshot.chunk_spares = 12;
    snapshot.chunk_spare_cap = 32;
    snapshot.chunks_allocated = 80;
    snapshot.session_bytes = units::mebi{20};
    snapshot.sessions = 2;
    const auto rows = doujin::cache_rows(snapshot);
    assert(rows.size() == 4);
    assert(rows[0].name == "Start cache" && rows[0].used == 12'900'000 && rows[0].budget == units::mebi{64});
    assert(rows[0].detail == "12.3 MiB of 64 MiB \xc2\xb7 140 audio files \xc2\xb7 in memory");
    assert(rows[1].name == "Archive cursor cache" && rows[1].budget == units::mebi{32});
    assert(rows[1].detail == "3 MiB of 32 MiB \xc2\xb7 5 sticky, 91 grid in 3 members \xc2\xb7 grid spacing 1 MiB \xc3\x97" "2, "
                             "4 MiB \xc3\x97" "1 \xc2\xb7 in memory");
    assert(rows[2].name == "Inflate windows" && rows[2].used == units::mebi{4} && rows[2].budget == 0);
    assert(rows[2].detail == "4 MiB in 64 chunks \xc2\xb7 12 spare of 32 \xc2\xb7 80 allocated \xc2\xb7 in memory");
    assert(rows[3].name == "Archive sessions" && rows[3].used == units::mebi{20} && rows[3].budget == 0);
    assert(rows[3].detail == "20 MiB in 2 sessions \xc2\xb7 in memory");
    CacheSnapshot empty;
    assert(doujin::cache_rows(empty)[1].detail == "0 B of 0 B \xc2\xb7 0 sticky, 0 grid in 0 members \xc2\xb7 in memory");
}
