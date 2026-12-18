#pragma once
// What an interrupted pass over an archive's tracks had read, kept until the archive is indexed or found changed.
#include "catalog_ingest.hpp"

#include <cstdint>
#include <string>

namespace doujin::archive_progress {

inline std::string version(std::uint64_t, const std::string&, const std::string&) { return {}; }
inline nlohmann::ordered_json load(sqlite3*, const std::string&, const std::string&) { return nlohmann::ordered_json::object(); }
inline void save(sqlite3*, const std::string&, const std::string&, const nlohmann::ordered_json&, std::int64_t) {}
inline void clear(sqlite3*, const std::string&) {}

}  // namespace doujin::archive_progress
