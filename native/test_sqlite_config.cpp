// The SQLite build options in native/sqlite_config.h, asked of the library itself. Owner-approved
// size step (2026-12-04): trim what is obviously removable, and only options SQLite documents as
// recommended (its OMIT options are otherwise unsupported with the amalgamation we build), and only
// for interfaces we never call (a later use fails to link instead of misbehaving).
#include "sqlite3.h"
#include <cassert>
#include <filesystem>
#include <string>

namespace {
// PRAGMA synchronous of a connection opening a WAL database (as every worker connection opens the
// live catalog; SQLite applies the WAL default to files that open in WAL mode).
int wal_synchronous() {
    const auto path = std::filesystem::temp_directory_path() / "doujin_test_sqlite_config.sqlite";
    std::filesystem::remove(path);
    sqlite3* db = nullptr;
    assert(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK);
    assert(sqlite3_exec(db, "PRAGMA journal_mode=WAL", nullptr, nullptr, nullptr) == SQLITE_OK);
    sqlite3_close(db);
    assert(sqlite3_open(path.string().c_str(), &db) == SQLITE_OK);
    sqlite3_stmt* row = nullptr;
    assert(sqlite3_prepare_v2(db, "PRAGMA synchronous", -1, &row, nullptr) == SQLITE_OK);
    assert(sqlite3_step(row) == SQLITE_ROW);
    const int level = sqlite3_column_int(row, 0);
    sqlite3_finalize(row);
    sqlite3_close(db);
    for (const auto* suffix : {"", "-wal", "-shm"}) std::filesystem::remove(path.string() + suffix);
    return level;
}
}  // namespace

int main() {
    // Already set before this change.
    assert(sqlite3_compileoption_used("OMIT_LOAD_EXTENSION"));
    assert(sqlite3_compileoption_used("DQS=0"));
    assert(sqlite3_compileoption_used("DEFAULT_FOREIGN_KEYS"));
    assert(sqlite3_compileoption_used("ENABLE_DBSTAT_VTAB"));
    // From SQLite's "Recommended Compile-time Options": deprecated interfaces, shared cache and
    // declared column types are never used; memory statistics are never read.
    assert(sqlite3_compileoption_used("OMIT_DEPRECATED"));
    assert(sqlite3_compileoption_used("OMIT_SHARED_CACHE"));
    assert(sqlite3_compileoption_used("OMIT_DECLTYPE"));
    assert(sqlite3_compileoption_used("DEFAULT_MEMSTATUS=0"));
    // USER DECISION 2026-12-04: WAL commits do not wait for the disk (NORMAL, SQLite's own advice
    // for WAL). A power cut can lose the last few commits but never corrupts the catalog; the
    // catalog is re-derivable (idle indexing redoes, playback re-sends heals).
    assert(sqlite3_compileoption_used("DEFAULT_WAL_SYNCHRONOUS=1"));
    assert(wal_synchronous() == 1);
    // Kept on purpose: the catalog uses the progress handler and several threads.
    assert(!sqlite3_compileoption_used("OMIT_PROGRESS_CALLBACK"));
    assert(!sqlite3_compileoption_used("THREADSAFE=0"));
}
