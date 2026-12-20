#pragma once
// Why a release has no tracks, read from the catalog.
#include "catalog_ingest.hpp"
#include "entry_outcome.hpp"

namespace doujin::entry_outcome {

inline Outcome of(sqlite3* db, std::int64_t release) {
    auto known = query(db, "SELECT offer_checked, offer_error FROM releases WHERE id=?", {release});
    if (!next(known.get()) || sqlite3_column_type(known.get(), 0) == SQLITE_NULL)
        return {Kind::retry, "its download link has not been looked up yet"};
    if (sqlite3_column_type(known.get(), 1) != SQLITE_NULL)
        return {Kind::retry, "its download link could not be looked up (" +
                                 std::string(reinterpret_cast<const char*>(sqlite3_column_text(known.get(), 1))) + ")"};
    known.reset();
    const auto text = [](sqlite3_stmt* row, int column) {
        const auto* value = sqlite3_column_text(row, column);
        return value ? std::string(reinterpret_cast<const char*>(value)) : std::string{};
    };
    std::optional<Outcome> gone;
    bool any = false;
    auto copies = query(db, "SELECT c.host, c.archive, c.archive_error FROM release_copies r JOIN copies c ON c.id=r.copy_id "
                            "WHERE r.release_id=? AND r.current=1 ORDER BY c.id", {release});
    while (next(copies.get())) {
        any = true;
        const auto host = text(copies.get(), 0);
        if (host != "mediafire.com" && host != "mega.nz") {
            if (!gone) gone = Outcome{Kind::gone, "it is kept on " + (host.empty() ? std::string("a host") : host) + ", which is not read"};
            continue;
        }
        if (sqlite3_column_type(copies.get(), 2) != SQLITE_NULL)
            return {Kind::retry, "its archive could not be read (" + text(copies.get(), 2) + ")"};
        if (sqlite3_column_type(copies.get(), 1) == SQLITE_NULL) return {Kind::retry, "its archive has not been read yet"};
        const auto archive = nlohmann::json::parse(text(copies.get(), 1), nullptr, false);
        if (archive.is_object() && archive.value("audio_members", nlohmann::json()).is_number_integer() &&
            archive.at("audio_members").get<std::int64_t>() > 0)
            return {Kind::ready, {}};
        const auto format = archive.is_object() && archive.value("format", nlohmann::json()).is_string()
                                ? archive.at("format").get<std::string>() : std::string{};
        if (!gone || gone->reason.find("which is not read") != std::string::npos)
            gone = format.empty() || format == "zip" || format == "rar"
                       ? Outcome{Kind::gone, "its archive holds nothing that can be played"}
                       : Outcome{Kind::gone, "its archive is a " + format + ", which cannot be read"};
    }
    if (gone) return *gone;
    return any ? Outcome{} : Outcome{Kind::gone, "the site names no download for it"};
}

}  // namespace doujin::entry_outcome
