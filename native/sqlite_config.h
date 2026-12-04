#pragma once

#define SQLITE_DEFAULT_FOREIGN_KEYS 1
#define SQLITE_DQS 0
#define SQLITE_OMIT_LOAD_EXTENSION
#define SQLITE_ENABLE_DBSTAT_VTAB
// From SQLite's "Recommended Compile-time Options", for interfaces the catalog never calls (a later
// use fails to link). Other SQLITE_OMIT_* options are unsupported with the amalgamation.
#define SQLITE_OMIT_DEPRECATED
#define SQLITE_OMIT_SHARED_CACHE
#define SQLITE_OMIT_DECLTYPE
#define SQLITE_DEFAULT_MEMSTATUS 0
