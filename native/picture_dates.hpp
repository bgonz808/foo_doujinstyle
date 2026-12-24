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
inline void ensure(sqlite3* db) {
    execute(db, "CREATE TABLE IF NOT EXISTS picture_absent(release INTEGER PRIMARY KEY, answered INTEGER NOT NULL)");
}

// Whether the site said so within `within` of `now`, and not at a time after it.
inline bool recent(sqlite3* db, std::int64_t release, std::int64_t now, std::chrono::hours within = picture_absence::kept) {
    ensure(db);
    auto row = query(db, "SELECT answered FROM picture_absent WHERE release=?", {release});
    if (!next(row.get())) return false;
    const auto answered = sqlite3_column_int64(row.get(), 0);
    return answered <= now && now - answered < std::chrono::duration_cast<std::chrono::seconds>(within).count();
}

inline void mark(sqlite3* db, std::int64_t release, std::int64_t now) {
    ensure(db);
    write(db, "INSERT OR REPLACE INTO picture_absent VALUES (?,?)", {release, now});
}

// Takes in the marker files of `folder` ("<release>.none", dated when the site answered) that say more than the
// catalog does, so that nothing is asked of the site again because the record moved. The files are left.
inline std::size_t adopt(sqlite3* db, const std::filesystem::path& folder, std::int64_t now) {
    ensure(db);
    std::size_t taken = 0;
    std::error_code error;
    for (std::filesystem::directory_iterator at(folder, error), end; !error && at != end; at.increment(error)) {
        const auto name = at->path().filename().string();
        const auto dot = name.find('.');
        if (dot == 0 || dot == name.npos || dot > 18 || name.substr(dot) != ".none" ||
            name.find_first_not_of("0123456789") != dot)
            continue;
        const auto written = picture_absence::written(at->path());
        if (!written || *written > now) continue;
        const auto release = std::stoll(name.substr(0, dot));
        auto row = query(db, "SELECT answered FROM picture_absent WHERE release=?", {release});
        if (next(row.get()) && sqlite3_column_int64(row.get(), 0) >= *written) continue;
        write(db, "INSERT OR REPLACE INTO picture_absent VALUES (?,?)", {release, *written});
        ++taken;
    }
    return taken;
}
}  // namespace absent

}  // namespace doujin::picture_dates
