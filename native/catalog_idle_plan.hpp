#pragma once

#include "catalog_index_plan.hpp"
#include "catalog_ingest.hpp"
#include "descriptor.hpp"
#include "zip_name_resolution.hpp"
#include <chrono>
#include <cstdint>
#include <stdexcept>
#include <string>
#include "units.hpp"

namespace doujin::idle_plan {
inline constexpr int browse = 1, details = 2, links = 4, zip = 8, tags = 16, covers = 32;
inline constexpr int max_jobs = 6;

// Member names decoded by older rules, or showing mojibake: the directory is read again.
inline bool stale_names(const nlohmann::json& archive) {
    const auto inventory = archive.find("inventory");
    if (inventory == archive.end() || !inventory->is_array()) return false;
    for (const auto& member : *inventory) {
        if (!member.is_object()) continue;
        const auto path = member.value("path", std::string());
        const auto name = member.find("zip_name");
        if (name != member.end() && name->is_object()) {
            try {
                if (zip_name::stale_cp437(decode_hex(name->value("raw", std::string())), name->value("encoding", std::string())))
                    return true;
            } catch (const std::exception&) {}
        }
        if (zip_name::looks_mojibake(path)) return true;
    }
    return false;
}

inline nlohmann::json select(sqlite3* db, int layers, std::int64_t now) {
    if (layers < 1 || layers > 63) throw std::runtime_error("Invalid idle indexing layer mask");
    nlohmann::json result{{"details", nlohmann::json::array()}, {"links", nlohmann::json::array()}, {"archives", nlohmann::json::array()}};
    if (layers & details) {
        auto rows = doujin::prepare(db, "SELECT id FROM releases WHERE json_valid(listing) AND "
            "json_type(listing,'$.download_offer') IS NULL AND json_type(listing,'$.listed_at') IS NULL "
            "ORDER BY id LIMIT 6");
        while (doujin::next(rows.get())) result["details"].push_back(sqlite3_column_int64(rows.get(), 0));
    }
    if (layers & links) {
        auto rows = doujin::prepare(db, "SELECT id,listing FROM releases WHERE offer_checked IS NULL "
            "AND json_valid(listing) AND json_extract(listing,'$.download_offer')=1 "
            "AND json_array_length(listing,'$.download_forms')>0 ORDER BY id LIMIT 6");
        while (doujin::next(rows.get())) {
            auto text = doujin::string_column(rows.get(), 1);
            if (text.size() > 65536) continue;
            auto record = nlohmann::json::parse(text, nullptr, false);
            if (!record.is_object()) continue;
            result["links"].push_back({{"id", sqlite3_column_int64(rows.get(), 0)}, {"listing", record}});
        }
    }
    if (!(layers & (zip | tags | covers))) return result;
    const auto rows_sql = std::string(R"SQL(
        SELECT c.id,c.share_url,c.host,c.offer,c.archive,c.archive_checked,
          CASE WHEN json_valid(c.archive) THEN
            (json_extract(c.archive,'$.format') IN )SQL" + content::publishable_catalog_formats_sql() + R"SQL( AND (
                 json_extract(c.archive,'$.header_probe_pass_complete') IS NULL
                 -- An attempted but incomplete pass waits for the retry TTL (?1), not every idle tick.
                 OR (json_extract(c.archive,'$.header_probe_pass_complete') IS NOT 1 AND c.archive_checked < ?1)
                 OR json_type(c.archive,'$.audio_probes') IS NULL
                 OR EXISTS (SELECT 1 FROM json_each(c.archive,'$.inventory') member
                     WHERE json_extract(member.value,'$.kind')='audio_candidate'
                       AND json_extract(member.value,'$.encrypted') IS NOT 1
                       AND json_extract(member.value,'$.zip_method') IN (0,8)
                       AND NOT EXISTS (SELECT 1 FROM json_each(c.archive,'$.audio_probes') probe
                                       WHERE probe.key=json_extract(member.value,'$.path')))
                 OR EXISTS (SELECT 1 FROM json_each(c.archive,'$.inventory') AS cue
                     WHERE json_extract(cue.value,'$.suffix')='.cue'
                       AND json_extract(cue.value,'$.encrypted') IS NOT 1
                       -- Image+CUE layout only: a track-per-file album has nothing to split.
                       AND EXISTS (SELECT 1 FROM json_each(c.archive,'$.inventory') AS image
                           WHERE json_extract(image.value,'$.kind')='audio_candidate'
                             AND lower(substr(json_extract(image.value,'$.path'), 1, length(json_extract(image.value,'$.path'))
                                              - length(json_extract(image.value,'$.suffix'))))
                               = lower(substr(json_extract(cue.value,'$.path'), 1, length(json_extract(cue.value,'$.path')) - 4)))
                       AND NOT EXISTS (SELECT 1 FROM json_each(c.archive,'$.cue_sheets') AS sheet
                                       WHERE sheet.key=json_extract(cue.value,'$.path')))))
               ELSE 0 END AS needs_headers
        FROM copies c WHERE c.host IN )SQL" + hosts::families_sql() + R"SQL(
          AND (c.archive_checked IS NULL OR c.archive_error IS NULL)
          AND EXISTS(SELECT 1 FROM release_copies rc WHERE rc.copy_id=c.id AND rc.current=1)
        ORDER BY c.id
    )SQL");
    auto rows = doujin::prepare(db, rows_sql.c_str());
    doujin::check(db, sqlite3_bind_int64(rows.get(), 1, now - index_plan::retry_ttl));
    while (doujin::next(rows.get()) && result["archives"].size() < max_jobs) {
        const auto id = sqlite3_column_int64(rows.get(), 0);
        const auto url = doujin::string_column(rows.get(), 1);
        const auto host = doujin::string_column(rows.get(), 2);
        const auto offer = doujin::string_column(rows.get(), 3);
        if (!index_plan::usable(url, host, offer)) continue;
        nlohmann::json archive = nullptr;
        if (sqlite3_column_type(rows.get(), 4) != SQLITE_NULL) {
            const auto raw = doujin::string_column(rows.get(), 4);
            if (raw.size() > units::mebi{2}) continue;
            archive = nlohmann::json::parse(raw, nullptr, false);
        }
        if (!archive.is_object()) archive = nlohmann::json::object();
        const auto kind = archive.value("format", nlohmann::json());
        const bool indexed = kind.is_string() && content::publishable_catalog_format(kind.get<std::string>());
        const bool new_directory = (layers & zip) && (sqlite3_column_type(rows.get(), 5) == SQLITE_NULL ||
                                                      stale_names(archive));
        const bool headers = (layers & tags) && (new_directory || (indexed && sqlite3_column_int(rows.get(), 6)));
        const bool cover = (layers & covers) && (indexed || new_directory) &&
            archive.value("cover_probe_attempted", nlohmann::json()) != true &&
            archive.value("cached_front_cover", nlohmann::json()) != true;
        if (!(new_directory || headers || cover)) continue;
        auto releases = doujin::prepare(db, "SELECT DISTINCT release_id FROM release_copies "
                                           "WHERE copy_id=? AND current=1 ORDER BY release_id");
        doujin::check(db, sqlite3_bind_int64(releases.get(), 1, id));
        auto ids = nlohmann::json::array();
        while (doujin::next(releases.get())) ids.push_back(sqlite3_column_int64(releases.get(), 0));
        if (!ids.empty()) result["archives"].push_back({{"id", id}, {"share_url", url},
            {"ids", std::move(ids)}, {"headers", headers}, {"cover", cover}});
    }
    return result;
}

inline nlohmann::json select(sqlite3* db, int layers) {
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return select(db, layers, static_cast<std::int64_t>(now));
}
} // namespace doujin::idle_plan
