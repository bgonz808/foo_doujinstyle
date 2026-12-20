#pragma once
// How much may be asked of the site, remembered across runs and shared by every worker using the catalog.
//
// Each kind of request (a download-link lookup, a picture) has an allowance: so many at once, one more every so many
// seconds, and never two closer together than a spacing. The site refusing connections pauses everything.
// Times are seconds since the epoch; they are kept in milliseconds.
#include "catalog_ingest.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <string>
#include <string_view>

namespace doujin::site_allowance {

struct Settings {
    int at_once = 20;
    double refill_seconds = 45;
    double apart_seconds = 1;
    double jitter = 0;  // the spacing varies by up to this share of itself, either way
    bool operator==(const Settings&) const = default;
};

// "at_once,refill_seconds,apart_seconds" as the player hands it to the worker; anything else is `otherwise`.
inline Settings parse(std::string_view text, const Settings& otherwise = {}) {
    double values[3]{};
    for (int at = 0; at < 3; ++at) {
        const auto comma = text.find(',');
        const auto field = text.substr(0, comma);
        if ((comma == text.npos) != (at == 2) || field.empty()) return otherwise;
        const auto [end, error] = std::from_chars(field.data(), field.data() + field.size(), values[at]);
        if (error != std::errc{} || end != field.data() + field.size()) return otherwise;
        text.remove_prefix(comma == text.npos ? text.size() : comma + 1);
    }
    if (values[0] < 1 || values[0] > 1000 || values[0] != std::floor(values[0]) || values[1] <= 0 || values[1] > 86400 ||
        values[2] < 0 || values[2] > 3600)
        return otherwise;
    return {static_cast<int>(values[0]), values[1], values[2]};
}

namespace detail {
inline constexpr const char* pause_row = "(paused)";

inline void ensure(sqlite3* db) {
    execute(db, "CREATE TABLE IF NOT EXISTS site_allowance(kind TEXT PRIMARY KEY, credit INTEGER NOT NULL, "
                "stamp INTEGER NOT NULL, last INTEGER NOT NULL)");
}
inline std::int64_t ms(double seconds) { return static_cast<std::int64_t>(std::llround(seconds * 1000)); }

// The spacing after the request made at `last`: the same whenever it is asked, different from one request to the next.
inline std::int64_t spacing(const Settings& settings, std::int64_t last) {
    const auto apart = ms(settings.apart_seconds);
    if (settings.jitter <= 0 || apart <= 0) return apart;
    auto mixed = static_cast<std::uint64_t>(last) + 0x9e3779b97f4a7c15ull;
    mixed = (mixed ^ (mixed >> 30)) * 0xbf58476d1ce4e5b9ull;
    mixed = (mixed ^ (mixed >> 27)) * 0x94d049bb133111ebull;
    mixed ^= mixed >> 31;
    const auto share = static_cast<double>(mixed >> 11) / 9007199254740992.0;  // from 0 up to 1
    return std::llround(static_cast<double>(apart) * (1 + std::min(settings.jitter, 0.9) * (2 * share - 1)));
}

// What is kept for a kind, as of `now`, under these settings. Credit is time earned towards requests: one request
// costs `refill_seconds` of it, and it never exceeds what `at_once` requests cost.
struct State {
    std::int64_t credit, last;
};
inline State read(sqlite3* db, const char* kind, const Settings& settings, double now) {
    ensure(db);
    const auto full = ms(settings.at_once * settings.refill_seconds);
    auto row = query(db, "SELECT credit, stamp, last FROM site_allowance WHERE kind=?", {kind});
    if (!next(row.get())) return {full, 0};
    const auto credit = static_cast<std::int64_t>(sqlite3_column_int64(row.get(), 0));
    const auto stamp = static_cast<std::int64_t>(sqlite3_column_int64(row.get(), 1));
    const auto earned = std::max<std::int64_t>(0, ms(now) - stamp);  // a clock set back earns nothing
    return {std::min(full, credit + std::min(earned, full)), static_cast<std::int64_t>(sqlite3_column_int64(row.get(), 2))};
}
}  // namespace detail

// Whole requests that may be made now.
inline int left(sqlite3* db, const char* kind, const Settings& settings, double now) {
    return static_cast<int>(detail::read(db, kind, settings, now).credit / detail::ms(settings.refill_seconds));
}

// Seconds until the next request of this kind may be made; zero when it may be made now. With a reserve, the
// request must leave that many in hand.
inline double wait(sqlite3* db, const char* kind, const Settings& settings, double now, int reserve = 0) {
    const auto state = detail::read(db, kind, settings, now);
    const auto since = detail::ms(now) - state.last;
    const auto spacing = detail::spacing(settings, state.last);
    const auto apart = since >= 0 && since < spacing ? spacing - since : 0;
    const auto refill = std::max<std::int64_t>(0, detail::ms(settings.refill_seconds) * (std::max(reserve, 0) + 1) - state.credit);
    return static_cast<double>(std::max(apart, refill)) / 1000;
}

// One request of this kind is being made now.
inline void spend(sqlite3* db, const char* kind, const Settings& settings, double now) {
    detail::ensure(db);
    Transaction transaction(db);
    const auto state = detail::read(db, kind, settings, now);
    write(db, "INSERT OR REPLACE INTO site_allowance VALUES (?,?,?,?)",
          {kind, std::max<std::int64_t>(0, state.credit - detail::ms(settings.refill_seconds)), detail::ms(now), detail::ms(now)});
    transaction.commit();
}

// The site refused: nothing is asked of it for this long.
inline void pause(sqlite3* db, double now, double seconds) {
    detail::ensure(db);
    write(db, "INSERT OR REPLACE INTO site_allowance VALUES (?,?,?,?)", {detail::pause_row, 0, detail::ms(now + seconds), 0});
}

// When a pause ends, while one is in force; zero otherwise.
inline double paused_until(sqlite3* db, double now) {
    detail::ensure(db);
    auto row = query(db, "SELECT stamp FROM site_allowance WHERE kind=?", {detail::pause_row});
    if (!next(row.get())) return 0;
    const auto until = static_cast<std::int64_t>(sqlite3_column_int64(row.get(), 0));
    return detail::ms(now) < until ? static_cast<double>(until) / 1000 : 0;
}

// Everything given back and any pause ended.
inline void reset(sqlite3* db) {
    detail::ensure(db);
    execute(db, "DELETE FROM site_allowance");
}

// The settings in force. Changing any of them gives everything back and ends any pause: that is how the listener
// resets the allowance without a new build. False when they were already in force.
inline bool configure(sqlite3* db, const Settings& settings, const char* row_kind = "(settings)") {
    detail::ensure(db);
    const std::int64_t wanted[3]{settings.at_once, detail::ms(settings.refill_seconds), detail::ms(settings.apart_seconds)};
    auto row = query(db, "SELECT credit, stamp, last FROM site_allowance WHERE kind=?", {row_kind});
    const bool known = next(row.get());
    const bool same = known && sqlite3_column_int64(row.get(), 0) == wanted[0] && sqlite3_column_int64(row.get(), 1) == wanted[1] &&
                      sqlite3_column_int64(row.get(), 2) == wanted[2];
    row.reset();
    if (same) return false;
    Transaction transaction(db);
    if (known) execute(db, "DELETE FROM site_allowance");
    write(db, "INSERT OR REPLACE INTO site_allowance VALUES (?,?,?,?)", {row_kind, wanted[0], wanted[1], wanted[2]});
    transaction.commit();
    return true;
}

}  // namespace doujin::site_allowance
