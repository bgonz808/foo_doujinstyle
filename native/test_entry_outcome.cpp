#include "entry_outcome_catalog.hpp"

#include <cassert>
#include <string>

using doujin::entry_outcome::Kind;

static auto database() {
    auto db = doujin::connect(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    doujin::execute(db.get(), R"SQL(
        CREATE TABLE releases(id INTEGER PRIMARY KEY, listing TEXT NOT NULL,
            offer_checked INTEGER, offer_error TEXT);
        CREATE TABLE copies(id INTEGER PRIMARY KEY, destination TEXT UNIQUE NOT NULL,
            share_url TEXT, host TEXT, offer TEXT,
            archive_checked INTEGER, archive_error TEXT, archive TEXT);
        CREATE TABLE release_copies(release_id INTEGER, copy_id INTEGER, source TEXT,
            first_seen INTEGER, last_seen INTEGER, current INTEGER,
            PRIMARY KEY(release_id,copy_id,source));
    )SQL");
    return db;
}

static void release(sqlite3* db, int id, bool checked, const char* error) {
    doujin::write(db, "INSERT INTO releases(id,listing,offer_checked,offer_error) VALUES (?,?,?,?)",
        {id, "{}", checked ? nlohmann::ordered_json(100) : nlohmann::ordered_json(),
         error ? nlohmann::ordered_json(error) : nlohmann::ordered_json()});
}
static void copy(sqlite3* db, int id, int of, const char* host, const char* archive, const char* error, int current = 1) {
    doujin::write(db, "INSERT INTO copies(id,destination,host,archive,archive_error) VALUES (?,?,?,?,?)",
        {id, "copy:" + std::to_string(id), host, archive ? nlohmann::ordered_json(archive) : nlohmann::ordered_json(),
         error ? nlohmann::ordered_json(error) : nlohmann::ordered_json()});
    doujin::write(db, "INSERT INTO release_copies VALUES (?,?,?,?,?,?)", {of, id, "doujinstyle", 1, 1, current});
}

int main() {
    auto holder = database();
    auto* db = holder.get();
    namespace outcome = doujin::entry_outcome;

    // Why a release has no tracks, from what the catalog holds: something that may yet work is tried again;
    // something that cannot is gone.
    release(db, 1, false, nullptr);                                   // its download link was never looked up
    assert(outcome::of(db, 1).kind == Kind::retry);
    release(db, 2, true, "WinHTTP response failed (12030)");          // the lookup failed
    assert(outcome::of(db, 2).kind == Kind::retry && outcome::of(db, 2).reason.find("12030") != std::string::npos);
    release(db, 3, true, nullptr);                                    // looked up: the site names no download
    assert(outcome::of(db, 3).kind == Kind::gone);
    release(db, 4, true, nullptr);
    copy(db, 40, 4, "mediafire.com", nullptr, nullptr);               // a link, its archive not read yet
    assert(outcome::of(db, 4).kind == Kind::retry);
    release(db, 5, true, nullptr);
    copy(db, 50, 5, "mediafire.com", nullptr, "MediaFire returned HTTP 503");
    assert(outcome::of(db, 5).kind == Kind::retry && outcome::of(db, 5).reason.find("503") != std::string::npos);
    release(db, 6, true, nullptr);
    copy(db, 60, 6, "mediafire.com", R"({"format":"7z","inspection":"No ZIP directory available"})", nullptr);
    assert(outcome::of(db, 6).kind == Kind::gone && outcome::of(db, 6).reason.find("7z") != std::string::npos);
    release(db, 7, true, nullptr);
    copy(db, 70, 7, "mediafire.com", R"({"format":"zip","audio_members":0})", nullptr);
    assert(outcome::of(db, 7).kind == Kind::gone);
    release(db, 8, true, nullptr);
    copy(db, 80, 8, "drive.google.com", nullptr, nullptr);            // a host this component does not read
    assert(outcome::of(db, 8).kind == Kind::gone && outcome::of(db, 8).reason.find("drive.google.com") != std::string::npos);

    // One copy that may yet work keeps the release for another try, whatever its other copies say; a copy that is
    // no longer current says nothing.
    release(db, 9, true, nullptr);
    copy(db, 90, 9, "mediafire.com", R"({"format":"7z"})", nullptr);
    copy(db, 91, 9, "mega.nz", nullptr, "timed out");
    assert(outcome::of(db, 9).kind == Kind::retry);
    release(db, 10, true, nullptr);
    copy(db, 100, 10, "mediafire.com", nullptr, "timed out", 0);
    assert(outcome::of(db, 10).kind == Kind::gone);

    // A release with audio in its archive is neither: its tracks are published.
    release(db, 11, true, nullptr);
    copy(db, 110, 11, "mediafire.com", R"({"format":"zip","audio_members":4})", nullptr);
    assert(outcome::of(db, 11).kind == Kind::ready);
    assert(outcome::of(db, 99).kind == Kind::retry);                  // not known at all

    // The line the worker writes for one, and its reading; text that would break the line is made plain.
    const auto line = outcome::line(6, {Kind::gone, "its archive is a 7z\tfile\n"});
    assert(line.front() == outcome::mark && line.find('\n') == line.npos);
    const auto read = outcome::read(line);
    assert(read && read->first == 6 && read->second.kind == Kind::gone && read->second.reason == "its archive is a 7z file");
    assert(!outcome::read("") && !outcome::read("\x1f" "x\tgone\twhy") && !outcome::read("\x1f" "6\tother\twhy"));
}
