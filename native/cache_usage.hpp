#pragma once

// The Caches page: each cache's memory against its budget, what it holds, and where it lives.
#include <cstdint>
#include <map>
#include <string>
#include <vector>
#include "trace_time.hpp"
#include "units.hpp"

namespace doujin {

// What every cache holds right now (the plugin fills it; cache_rows words it).
struct CacheSnapshot {
    std::uint64_t start_bytes = 0, start_budget = 0, start_files = 0;
    std::uint64_t cursor_bytes = 0, cursor_budget = 0, cursor_members = 0, cursor_sticky = 0, cursor_grid = 0;
    std::map<std::uint64_t, std::uint64_t> cursor_spacing;  // grid spacing -> members at it
    std::uint64_t chunks_in_use = 0, chunk_spares = 0, chunk_spare_cap = 0, chunks_allocated = 0;
    std::uint64_t session_bytes = 0, sessions = 0;
};

struct CacheRow {
    std::string name;
    std::uint64_t used = 0, budget = 0;  // budget 0: no fixed budget
    std::string detail;
};

inline std::vector<CacheRow> cache_rows(const CacheSnapshot& snapshot) {
    const auto size = [](std::uint64_t bytes) { return iec_label(static_cast<double>(bytes)); };
    const std::string dot = " \xc2\xb7 ", memory = dot + "in memory";
    std::string spacing;
    for (const auto& [step, members] : snapshot.cursor_spacing)
        spacing += (spacing.empty() ? dot + "grid spacing " : ", ") + size(step) + " \xc3\x97" + std::to_string(members);
    const auto window_bytes = snapshot.chunks_in_use * units::kibi{64};
    return {
        {"Start cache", snapshot.start_bytes, snapshot.start_budget,
         size(snapshot.start_bytes) + " of " + size(snapshot.start_budget) + dot + std::to_string(snapshot.start_files) +
             " audio files" + memory},
        {"Archive cursor cache", snapshot.cursor_bytes, snapshot.cursor_budget,
         size(snapshot.cursor_bytes) + " of " + size(snapshot.cursor_budget) + dot + std::to_string(snapshot.cursor_sticky) +
             " sticky, " + std::to_string(snapshot.cursor_grid) + " grid in " + std::to_string(snapshot.cursor_members) +
             " members" + spacing + memory},
        {"Inflate windows", window_bytes, 0,
         size(window_bytes) + " in " + std::to_string(snapshot.chunks_in_use) + " chunks" + dot +
             std::to_string(snapshot.chunk_spares) + " spare of " + std::to_string(snapshot.chunk_spare_cap) + dot +
             std::to_string(snapshot.chunks_allocated) + " allocated" + memory},
        {"Archive sessions", snapshot.session_bytes, 0,
         size(snapshot.session_bytes) + " in " + std::to_string(snapshot.sessions) + " sessions" + memory},
    };
}

// The plugin's caches now (component.cpp); the Statistics page draws them (search.cpp).
CacheSnapshot cache_snapshot();
}  // namespace doujin
