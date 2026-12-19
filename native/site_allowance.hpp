#pragma once
// How much may be asked of the site, remembered across runs.
#include "catalog_ingest.hpp"

#include <string>
#include <string_view>

namespace doujin::site_allowance {

struct Settings {
    int at_once = 20;
    double refill_seconds = 45;
    double apart_seconds = 1;
    bool operator==(const Settings&) const = default;
};

inline Settings parse(std::string_view) { return {}; }
inline double wait(sqlite3*, const char*, const Settings&, double) { return 0; }
inline void spend(sqlite3*, const char*, const Settings&, double) {}
inline int left(sqlite3*, const char*, const Settings&, double) { return 0; }
inline void reset(sqlite3*) {}
inline void pause(sqlite3*, double, double) {}
inline double paused_until(sqlite3*, double) { return 0; }

}  // namespace doujin::site_allowance
