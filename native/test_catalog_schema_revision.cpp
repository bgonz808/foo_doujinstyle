// A new catalog gets the current schema and only that revision opens: no migration from older catalogs (#181).
#include "catalog_ingest.hpp"
#include <cassert>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>

namespace {
int version(sqlite3* db) {
    auto row = doujin::prepare(db, "PRAGMA user_version");
    assert(doujin::next(row.get()));
    return sqlite3_column_int(row.get(), 0);
}
} // namespace

int main() {
    namespace fs = std::filesystem;
    const auto folder = fs::temp_directory_path() / ("dj-schema-" + std::to_string(std::random_device{}()));
    assert(fs::create_directory(folder));
    {
        auto db = doujin::connect((folder / "new.sqlite").string(), SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE);
        doujin::initialize_catalog(db.get(), {{"wal", false}});
        assert(version(db.get()) == 2);
        doujin::initialize_catalog(db.get(), {{"wal", false}});
        assert(version(db.get()) == 2);
    }
    for (const int old : {1, 3}) {
        const auto path = (folder / ("v" + std::to_string(old) + ".sqlite")).string();
        auto db = doujin::connect(path, SQLITE_OPEN_CREATE | SQLITE_OPEN_READWRITE);
        doujin::execute(db.get(), ("PRAGMA user_version=" + std::to_string(old)).c_str());
        bool refused = false;
        try {
            doujin::initialize_catalog(db.get(), {{"wal", false}});
        } catch (const std::runtime_error&) {
            refused = true;
        }
        assert(refused);
        assert(version(db.get()) == old);
    }
    fs::remove_all(folder);
    return 0;
}
