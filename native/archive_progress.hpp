#pragma once
// What an interrupted pass over an archive's tracks had read, kept until the archive is indexed or found changed.
#include "catalog_ingest.hpp"

#include <cstdint>
#include <string>

namespace doujin::archive_progress {

inline void ensure(sqlite3* db) {
    execute(db, "CREATE TABLE IF NOT EXISTS archive_progress(url TEXT PRIMARY KEY, version TEXT NOT NULL, "
                "probes TEXT NOT NULL, saved INTEGER NOT NULL)");
}

// The archive's state as the host reports it: progress is reused only for the same state.
inline std::string version(std::uint64_t size, const std::string& etag, const std::string& modified) {
    return nlohmann::ordered_json::array({size, etag, modified}).dump();
}

inline void clear(sqlite3* db, const std::string& url) {
    ensure(db);
    write(db, "DELETE FROM archive_progress WHERE url=?", {url});
}

// The track headers kept for this archive in this state, by member name; empty when there are none. Progress kept
// for another state of the archive is dropped.
inline nlohmann::ordered_json load(sqlite3* db, const std::string& url, const std::string& state) {
    ensure(db);
    auto found = prepare(db, "SELECT version, probes FROM archive_progress WHERE url=?");
    doujin::bind(found.get(), 1, url);  // qualified: an unqualified call finds std::bind
    if (!next(found.get())) return nlohmann::ordered_json::object();
    const auto text = [&](int column) {
        const auto* bytes = sqlite3_column_text(found.get(), column);
        return std::string(bytes ? reinterpret_cast<const char*>(bytes) : "",
                           static_cast<std::size_t>(sqlite3_column_bytes(found.get(), column)));
    };
    const auto kept_state = text(0);
    auto probes = nlohmann::ordered_json::parse(text(1), nullptr, false);
    found.reset();
    if (kept_state != state || !probes.is_object()) {
        clear(db, url);
        return nlohmann::ordered_json::object();
    }
    return probes;
}

inline void save(sqlite3* db, const std::string& url, const std::string& state, const nlohmann::ordered_json& probes,
                 std::int64_t now) {
    ensure(db);
    write(db, "INSERT OR REPLACE INTO archive_progress VALUES (?,?,?,?)", {url, state, probes.dump(), now});
}

}  // namespace doujin::archive_progress
