#pragma once
// Why a release has no tracks, read from the catalog.
#include "catalog_ingest.hpp"
#include "entry_outcome.hpp"
#include "hosts.hpp"

namespace doujin::entry_outcome {

// Why an archive that was read gave no tracks.
inline std::string without_tracks(const nlohmann::json& archive, const std::string& format) {
    if (format == "unknown") {
        // Not an archive: what its first bytes are (content_kind.hpp).
        const auto container = archive.value("container", nlohmann::json());
        const auto kind = container.is_object() && container.value("kind", nlohmann::json()).is_string()
                              ? container.at("kind").get<std::string>() : std::string("unknown");
        for (const std::string_view audio : {"flac", "wave", "ogg", "mp4", "mp3", "aac_adts", "aiff", "ape", "wavpack", "tta"})
            if (kind == audio) return "its download is one audio file (" + kind + "), not an archive, which is not read yet";
        return "its download is of a kind that is not known";
    }
    if (!format.empty() && format != "zip" && format != "rar" && !(archive.is_object() && archive.contains("listed_by")))
        return "its archive is a " + format + ", which cannot be read";
    // The music may be in an archive inside it.
    const auto rar = archive.is_object() ? archive.value("rar", nlohmann::json()) : nlohmann::json();
    const auto inventory = archive.is_object() && archive.value("inventory", nlohmann::json()).is_array()
                               ? archive.at("inventory")
                               : rar.is_object() ? rar.value("inventory", nlohmann::json()) : nlohmann::json();
    std::size_t inside = 0;
    std::string name;
    if (inventory.is_array())
        for (const auto& member : inventory) {
            if (!member.is_object() || member.value("kind", nlohmann::json()) != "archive") continue;
            if (!inside++ && member.value("path", nlohmann::json()).is_string()) {
                name = member.at("path").get<std::string>();
                name = name.substr(name.find_last_of('/') == name.npos ? 0 : name.find_last_of('/') + 1);
            }
        }
    if (inside == 1 && !name.empty())
        return "its music is in an archive inside its archive (" + name + "), which is not opened";
    if (inside) return "its music is in " + std::to_string(inside) + " archives inside its archive, which are not opened";
    return "its archive holds nothing that can be played";
}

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
    std::optional<Outcome> gone, unpack;
    bool any = false;
    auto copies = query(db, "SELECT c.host, c.archive, c.archive_error, c.share_url FROM release_copies r JOIN copies c ON c.id=r.copy_id "
                            "WHERE r.release_id=? AND r.current=1 ORDER BY c.id", {release});
    while (next(copies.get())) {
        any = true;
        const auto host = text(copies.get(), 0);
        if (!hosts::reads(host)) {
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
        // Only foobar2000's archive unpacker reads it, and it has not listed it yet: the player is to ask it.
        if (const auto* named = content::archive_format_named(format);
            named && !named->member_places && !(archive.is_object() && archive.contains("listed_by"))) {
            const auto link = text(copies.get(), 3);
            if (link.starts_with("https://") || link.starts_with("http://")) {
                if (!unpack)
                    unpack = Outcome{Kind::unpack, "its archive is a " + format + ", which foobar2000's archive unpacker is to list",
                                     format, link};
                continue;
            }
        }
        if (!gone || gone->reason.find("which is not read") != std::string::npos)
            gone = Outcome{Kind::gone, without_tracks(archive, format)};
    }
    if (unpack) return *unpack;
    if (gone) return *gone;
    return any ? Outcome{} : Outcome{Kind::gone, "the site names no download for it"};
}

}  // namespace doujin::entry_outcome
