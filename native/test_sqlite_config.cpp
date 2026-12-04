// The SQLite build options in native/sqlite_config.h, asked of the library itself. Owner-approved
// size step (2026-12-04): trim what is obviously removable, and only options SQLite documents as
// recommended (its OMIT options are otherwise unsupported with the amalgamation we build), and only
// for interfaces we never call (a later use fails to link instead of misbehaving).
#include "sqlite3.h"
#include <cassert>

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
    // Kept on purpose: the catalog uses the progress handler and several threads.
    assert(!sqlite3_compileoption_used("OMIT_PROGRESS_CALLBACK"));
    assert(!sqlite3_compileoption_used("THREADSAFE=0"));
}
