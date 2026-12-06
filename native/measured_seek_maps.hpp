#pragma once

// Seek maps measured while a disc image plays, kept in the catalog (the source of truth) so every
// .djt written from it carries what they resolve: a CUE track's own bitrate, from the bytes
// between its two ends. Owner direction (2026-12-04): playback heals the reference library, and a
// regeneration reaches the same conclusion; no side cache.
//
// Keyed by the URL and MEMBER a published reference carries (what playback knows), and valid only
// for the member identity measured (CRC + size): a member changed at the host is never described
// by another's measurements. Like catalog_post_attempts, the table is created on first write only,
// so older v2 catalogs need no migration and reads never create it.
#include "catalog_ingest.hpp"
#include "flac_seek_points.hpp"
#include <cstdint>
#include <limits>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "units.hpp"

namespace doujin::measured {

// How points are measured (frame headers confirmed by the next header, from bytes playback read).
// Bump when that changes: a newer method's map replaces an older one's, never the reverse.
inline constexpr std::uint32_t method_version = 1;
inline constexpr std::size_t max_map_bytes = doujin::kib(64);

inline constexpr char create_sql[] = R"SQL(
CREATE TABLE IF NOT EXISTS measured_seek_maps (
 url TEXT NOT NULL,
 member TEXT NOT NULL,
 crc32 INTEGER NOT NULL,
 size INTEGER NOT NULL,
 method INTEGER NOT NULL,
 map BLOB NOT NULL,
 measured_at INTEGER NOT NULL,
 PRIMARY KEY (url, member)
);
)SQL";

struct Member {
    std::uint32_t crc = 0;
    std::uint64_t size = 0;
    std::uint32_t method = 0;
    flac::SavedMap map;
};
using Members = std::map<std::string, Member>;  // by MEMBER

namespace detail {
inline bool table_exists(sqlite3* db) {
    auto row = prepare(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='measured_seek_maps'");
    return next(row.get());
}

inline bool same_stream(const flac::Metadata& a, const flac::Metadata& b) {
    return a.sample_rate == b.sample_rate && a.total_samples == b.total_samples && a.audio_offset == b.audio_offset &&
           a.padding && b.padding && a.padding->header_offset == b.padding->header_offset &&
           a.padding->length == b.padding->length;
}

inline std::optional<flac::SavedMap> read_blob(sqlite3_stmt* row, int column) {
    if (sqlite3_column_type(row, column) != SQLITE_BLOB) return std::nullopt;
    const auto* bytes = static_cast<const std::uint8_t*>(sqlite3_column_blob(row, column));
    const auto size = static_cast<std::size_t>(sqlite3_column_bytes(row, column));
    if (!bytes || size > max_map_bytes) return std::nullopt;
    return flac::read_seek_map(std::span(bytes, size));
}
}  // namespace detail

// Records a member's map. Same identity, stream and method: the points merge (bounded by the map's
// capacity). A different identity or stream replaces (the member changed); a newer method
// replaces; an older one never overwrites. Returns whether the stored map changed.
inline bool record(sqlite3* db, std::string_view url, std::string_view member, std::uint32_t crc,
                   std::uint64_t size, std::uint32_t method, std::span<const std::uint8_t> map, std::int64_t now) {
    if (url.empty() || member.empty() || map.size() > max_map_bytes ||
        size > static_cast<std::uint64_t>(std::numeric_limits<sqlite3_int64>::max()))
        throw std::runtime_error("Invalid measured seek map");
    auto incoming = flac::read_seek_map(map);
    if (!incoming || incoming->points.empty()) throw std::runtime_error("Invalid measured seek map");
    // CREATE is idempotent and stays outside the transaction (as the POST ledger does).
    check(db, sqlite3_exec(db, create_sql, nullptr, nullptr, nullptr));
    Transaction transaction(db);
    auto points = std::move(incoming->points);
    {
        auto row = prepare(db, "SELECT crc32,size,method,map FROM measured_seek_maps WHERE url=? AND member=?");
        bind(row.get(), 1, url);
        bind(row.get(), 2, member);
        if (next(row.get())) {
            const auto saved = detail::read_blob(row.get(), 3);
            const auto stored_method = static_cast<std::uint32_t>(sqlite3_column_int64(row.get(), 2));
            const bool same = saved && static_cast<std::uint32_t>(sqlite3_column_int64(row.get(), 0)) == crc &&
                              static_cast<std::uint64_t>(sqlite3_column_int64(row.get(), 1)) == size &&
                              detail::same_stream(saved->meta, incoming->meta);
            if (same && method < stored_method) return false;
            if (same && method == stored_method) {
                points = flac::merge_points(saved->points, points, flac::seektable_capacity(*incoming->meta.padding));  // NOLINT(bugprone-unchecked-optional-access): read_seek_map sets padding
                if (points == saved->points) return false;
            }
        }
    }
    const auto bytes = flac::encode_seek_map(incoming->meta, points);
    auto upsert = prepare(db, "INSERT INTO measured_seek_maps VALUES (?,?,?,?,?,?,?) ON CONFLICT(url,member) DO UPDATE "
                              "SET crc32=excluded.crc32,size=excluded.size,method=excluded.method,map=excluded.map,"
                              "measured_at=excluded.measured_at");
    bind(upsert.get(), 1, url);
    bind(upsert.get(), 2, member);
    check(db, sqlite3_bind_int64(upsert.get(), 3, crc));
    check(db, sqlite3_bind_int64(upsert.get(), 4, static_cast<sqlite3_int64>(size)));
    check(db, sqlite3_bind_int64(upsert.get(), 5, method));
    check(db, sqlite3_bind_blob64(upsert.get(), 6, bytes.data(), bytes.size(), SQLITE_TRANSIENT));
    check(db, sqlite3_bind_int64(upsert.get(), 7, now));
    if (sqlite3_step(upsert.get()) != SQLITE_DONE) throw std::runtime_error("Could not record the measured seek map");
    upsert.reset();
    transaction.commit();
    return true;
}

// Measured maps for one published URL; none while the table does not exist (never created here).
// A damaged row is skipped: the catalog's other facts stand without it.
inline Members for_url(sqlite3* db, std::string_view url) {
    Members found;
    if (!detail::table_exists(db)) return found;
    auto row = prepare(db, "SELECT member,crc32,size,method,map FROM measured_seek_maps WHERE url=?");
    bind(row.get(), 1, url);
    while (next(row.get())) {
        auto saved = detail::read_blob(row.get(), 4);
        if (!saved || sqlite3_column_type(row.get(), 0) != SQLITE_TEXT) continue;
        found[string_column(row.get(), 0)] = Member{static_cast<std::uint32_t>(sqlite3_column_int64(row.get(), 1)),
                                                    static_cast<std::uint64_t>(sqlite3_column_int64(row.get(), 2)),
                                                    static_cast<std::uint32_t>(sqlite3_column_int64(row.get(), 3)),
                                                    std::move(*saved)};
    }
    return found;
}

}  // namespace doujin::measured
