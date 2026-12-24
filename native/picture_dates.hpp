#pragma once
// What the site said of each picture when it was last fetched, so that asking again can be answered "not modified".
#include "catalog_ingest.hpp"
#include "picture_absence.hpp"
#include "site_links.hpp"

#include <algorithm>
#include <filesystem>
#include <cstdint>
#include <string>
#include <string_view>

namespace doujin::picture_dates {

// The Last-Modified date and the ETag of the answer that brought the picture; either may be absent.
struct Known {
    std::string modified, etag;
    bool operator==(const Known&) const = default;
};

namespace detail {
inline void ensure(sqlite3* db) {
    execute(db, "CREATE TABLE IF NOT EXISTS picture_dates(name TEXT PRIMARY KEY, modified TEXT NOT NULL, "
                "etag TEXT NOT NULL, checked INTEGER NOT NULL)");
}
// A value that can go back to the site in a header line.
inline bool sendable(std::string_view value) {
    return !value.empty() && value.size() <= 512 &&
           std::all_of(value.begin(), value.end(), [](char ch) { return ch >= 0x20 && ch < 0x7f; });
}
}  // namespace detail

inline Known known(sqlite3* db, std::string_view name) {
    detail::ensure(db);
    auto row = query(db, "SELECT modified, etag FROM picture_dates WHERE name=?", {std::string(name)});
    if (!next(row.get())) return {};
    return {reinterpret_cast<const char*>(sqlite3_column_text(row.get(), 0)),
            reinterpret_cast<const char*>(sqlite3_column_text(row.get(), 1))};
}

// An answer that said nothing of the picture leaves what was kept as it is.
inline void keep(sqlite3* db, std::string_view name, const Known& said, std::int64_t now) {
    detail::ensure(db);
    if (said == Known{}) return;
    write(db, "INSERT OR REPLACE INTO picture_dates VALUES (?,?,?,?)", {std::string(name), said.modified, said.etag, now});
}

// The header lines that ask for the picture only if it is no longer what we hold. A weak ETag is not sent back.
inline std::string conditions(const Known& held) {
    std::string lines;
    if (detail::sendable(held.etag) && !held.etag.starts_with("W/")) lines += "If-None-Match: " + held.etag + "\r\n";
    if (detail::sendable(held.modified)) lines += "If-Modified-Since: " + held.modified + "\r\n";
    return lines;
}

// The page a picture is asked for from: the release's own page, which does not move; the front page for the
// site's own icon.
inline std::string referrer(std::int64_t release) {
    return release > 0 ? discovery::release_url(release) : std::string(discovery::origin) + "/";
}


// A release the site said it has no picture for, and when (seconds since 1970): kept in the catalog beside the
// dates. It holds when the site answered, never when to ask again, so a changed setting applies to what is kept.
namespace absent {
inline bool recent(sqlite3*, std::int64_t, std::int64_t, std::chrono::hours = picture_absence::kept) { return false; }
inline void mark(sqlite3*, std::int64_t, std::int64_t) {}
inline std::size_t adopt(sqlite3*, const std::filesystem::path&, std::int64_t) { return 0; }
}  // namespace absent

}  // namespace doujin::picture_dates
