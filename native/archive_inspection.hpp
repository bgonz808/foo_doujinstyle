#pragma once

// Shared archive inspection policy for MediaFire, MEGA, and the local test backend.
// One validated ZIP reader owns ranges, member classification, header probes, and
// cover selection. No provider-specific ZIP traversal and no Python callbacks.
#include "catalog_zip_range.hpp"
#include "content_kind.hpp"
#include "rar_catalog.hpp"
#include "rar_unpack.hpp"
#include "cue_sheet.hpp"
#include "zip_inventory.hpp"
#include "zip_name_resolution.hpp"
#include "audio_prefix.hpp"
#include "catalog_filename_hint.hpp"
#include "third_party/json.hpp"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <optional>
#include <stdexcept>
#include <tuple>

#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "units.hpp"

namespace doujin::archive_inspection {

struct Options {
    bool headers = false;
    bool cover = false;
    unsigned member_requests = 12;
    std::size_t cover_limit = units::kibi{96};
};

// A pass over an archive's tracks that can be interrupted and taken up again.
struct Progress {
    const nlohmann::ordered_json* known = nullptr;  // track headers kept from an earlier pass, by member name
    std::function<void(const std::string&, const nlohmann::ordered_json&)> learned;  // each header as it is read
    std::stop_token stop;
};

// The pass was asked to stop; what it had read was handed to `learned`.
class Stopped : public std::runtime_error {
public:
    Stopped() : std::runtime_error("Archive job cancelled") {}
};

// Legacy catalog vocabulary for non-ZIP heads, derived from the content registry.
inline std::string format(std::string_view magic) {
    switch (content::sniff(magic, {}).kind) {
    case content::Kind::rar4:
    case content::Kind::rar5: return "rar";
    case content::Kind::seven_zip: return "7z";
    case content::Kind::gzip: return "gzip";
    case content::Kind::zip: return "zip_invalid_or_incomplete";
    default: return "unknown";
    }
}

inline constexpr std::size_t head_probe_bytes = units::kibi{64};

inline std::string_view evidence_name(content::Evidence evidence) {
    switch (evidence) {
    case content::Evidence::magic: return "magic";
    case content::Evidence::weak_magic: return "weak_magic";
    case content::Evidence::extension: return "extension";
    default: return "none";
    }
}

inline nlohmann::ordered_json rar_summary(const rar::Catalog& catalog) {
    nlohmann::ordered_json out{{"version", catalog.version == rar::Version::rar5 ? "rar5" : "rar4"}, {"complete", catalog.complete},
             {"solid_archive", catalog.solid_archive}, {"encrypted_headers", catalog.encrypted_headers},
             {"volume", catalog.volume}};
    std::size_t members = 0, directories = 0, stored = 0, compressed = 0, solid = 0, encrypted = 0, split = 0,
                audio = 0, stored_audio = 0, metadata = 0;
    nlohmann::ordered_json inventory = nlohmann::ordered_json::array();
    for (const auto& m : catalog.members) {
        if (m.directory) { ++directories; continue; }
        ++members;
        stored += m.stored;
        compressed += !m.stored;
        solid += m.solid;
        encrypted += m.encrypted;
        split += m.split;
        const auto kind = zip_inventory::kind(zip_inventory::suffix(m.name), false);
        if (kind == "audio_candidate") { ++audio; stored_audio += m.stored; }
        if (kind == "metadata") ++metadata;
        if (inventory.size() < 4096)
            inventory.push_back({{"path", m.name}, {"name_encoding", m.name_encoding}, {"kind", kind},
                {"method", m.method}, {"unpack_version", m.unpack_version}, {"stored", m.stored},
                {"encrypted", m.encrypted}, {"solid", m.solid}, {"split", m.split}, {"packed", m.packed},
                {"size", m.size}, {"crc32", m.has_crc ? nlohmann::ordered_json(m.crc32) : nlohmann::ordered_json()}, {"checksum", m.has_crc ? "crc32" : m.has_blake2 ? "blake2sp" : "none"}, {"data_offset", m.data_offset},
                {"header_offset", m.header_offset}, {"header_size", m.header_size}});
    }
    out["members"] = members;
    out["directories"] = directories;
    out["stored"] = stored;
    out["compressed"] = compressed;
    out["solid_members"] = solid;
    out["encrypted_members"] = encrypted;
    out["split_members"] = split;
    out["audio_candidates"] = audio;
    out["stored_audio_candidates"] = stored_audio;
    out["metadata_members"] = metadata;
    out["inventory"] = std::move(inventory);
    return out;
}

// RAR members in the shared inventory record schema (zip_inventory::project input).
// Stored members map to method 0 with the data offset as locator; compressed members get
// an out-of-ZIP-range method, and say how they are packed when they can be read on their own;
// split or CRC-less members are unsupported.
inline bool rar_header_readable(const rar::Catalog& catalog, const rar::Member& m);
inline nlohmann::ordered_json rar_records(const rar::Catalog& catalog) {
    nlohmann::ordered_json records = nlohmann::ordered_json::array();
    for (const auto& m : catalog.members) {
        const bool told_apart = m.has_crc || (m.stored && m.has_blake2);
        const unsigned method = (m.split || !told_apart) ? 0xFFFFu : m.stored ? 0u : (0x8000u | (m.method & 0x7FFFu));
        records.push_back({{"filename", m.directory ? m.name + "/" : m.name}, {"compress_size", m.packed},
            {"file_size", m.size}, {"CRC", rar::identity(m)}, {"header_offset", m.data_offset},
            {"compress_type", method}, {"flag_bits", m.encrypted ? 1u : 0u}, {"encoding", m.name_encoding}});
        if (!m.stored && rar_header_readable(catalog, m))
            records.back()["coding"] = format_member_coding(
                {rar::unpack_method(catalog.version == rar::Version::rar5, m.unpack_version), m.dictionary});
    }
    return records;
}

inline nlohmann::ordered_json stats(const CatalogZipRange& reader);

// Front cover choice shared by every container: shallowest, then smallest, then name.
struct CoverCandidate { std::size_t depth, bytes, index; std::string name; };
inline std::optional<CoverCandidate> front_cover(const std::vector<CoverCandidate>& eligible) {
    std::vector<CoverCandidate> covers;
    for (const auto& item : eligible) {
        const auto ext = zip_inventory::suffix(zip_inventory::path_slashes(item.name));
        if (ext != ".jpg" && ext != ".jpeg" && ext != ".png") continue;
        const auto slash = item.name.find_last_of("/\\");
        const auto filename = item.name.substr(slash == item.name.npos ? 0 : slash + 1);
        std::string stem = filename.substr(0, filename.find_last_of('.'));
        std::erase_if(stem, [](unsigned char ch) { return ch == '_' || ch == '-' || ch == ' '; });
        std::transform(stem.begin(), stem.end(), stem.begin(), [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
        if (stem != "front" && stem != "frontcover" && stem != "cover" && stem != "folder" && stem != "jacket") continue;
        covers.push_back({static_cast<std::size_t>(std::count(item.name.begin(), item.name.end(), '/')),
                          item.bytes, item.index, item.name});
    }
    if (covers.empty()) return std::nullopt;
    return *std::min_element(covers.begin(), covers.end(), [](const auto& a, const auto& b) {
        return std::tie(a.depth, a.bytes, a.name) < std::tie(b.depth, b.bytes, b.name);
    });
}

inline bool cover_payload(nlohmann::ordered_json& result, const std::string& name, const std::string& data, std::size_t limit) {
    if (data.size() > limit || !(data.starts_with("\xff\xd8\xff") || data.starts_with("\x89PNG\r\n\x1a\n")))
        return false;
    static constexpr char digits[] = "0123456789abcdef";
    std::string hex; hex.reserve(data.size() * 2);
    for (unsigned char byte : data) { hex.push_back(digits[byte >> 4]); hex.push_back(digits[byte & 15]); }
    result["cached_front_cover"] = name;
    result["cover_payload"] = std::move(hex);
    return true;
}

// A CUE sheet as indexed: parsed tracks with CD-frame ranges and FILE names resolved to members.
// "status" is parsed | malformed | undecodable | compressed | an I/O error (re-probed later).
inline nlohmann::ordered_json cue_json(std::string_view cue_path, std::string_view raw, const std::vector<std::string>& paths) {
    const auto decoded = cue::decode(raw);
    if (!decoded) return {{"status", "undecodable"}};
    const auto sheet = cue::parse(decoded->text);
    if (!sheet) return {{"status", "malformed"}, {"encoding", decoded->encoding}};
    nlohmann::ordered_json out{{"status", "parsed"}, {"encoding", decoded->encoding}};
    const auto text_field = [&](const char* key, const std::string& value) { if (!value.empty()) out[key] = value; };
    text_field("title", sheet->title);
    text_field("performer", sheet->performer);
    text_field("songwriter", sheet->songwriter);
    text_field("genre", sheet->genre);
    text_field("date", sheet->date);
    text_field("catalog", sheet->catalog);
    text_field("comment", sheet->comment);
    if (sheet->disc_number) out["disc_number"] = sheet->disc_number;
    if (sheet->total_discs) out["total_discs"] = sheet->total_discs;
    nlohmann::ordered_json files = nlohmann::ordered_json::array();
    for (const auto& file : sheet->files) {
        nlohmann::ordered_json tracks = nlohmann::ordered_json::array();
        for (std::size_t i = 0; i < file.tracks.size(); ++i) {
            const auto& t = file.tracks[i];
            nlohmann::ordered_json track{{"number", t.number}, {"start", t.start}};
            if (i + 1 < file.tracks.size()) track["end"] = file.tracks[i + 1].start;
            for (const auto& [key, value] : {std::pair{"title", &t.title}, std::pair{"performer", &t.performer},
                                             std::pair{"songwriter", &t.songwriter}, std::pair{"isrc", &t.isrc}})
                if (!value->empty()) track[key] = *value;
            tracks.push_back(std::move(track));
        }
        const auto member = cue::resolve(cue_path, file.name, paths);
        files.push_back({{"name", file.name}, {"member", member ? nlohmann::ordered_json(*member) : nlohmann::ordered_json()}, {"tracks", std::move(tracks)}});
    }
    out["files"] = std::move(files);
    return out;
}

inline bool cue_member(std::string_view path) {
    return zip_inventory::suffix(zip_inventory::path_slashes(path)) == ".cue";
}

// Sequential RAR header walk allowance: one small range per member header (headers are
// interleaved with member data). Walks beyond it are reported as incomplete, never guessed.
inline constexpr std::size_t rar_walk_bytes = units::mebi{1};
inline constexpr unsigned rar_walk_requests = 64;

// Stored member bytes [0, want) addressed by the walked data offset; CRC-checked when whole.
inline std::string rar_stored_prefix(CatalogZipRange& reader, const rar::Member& m, std::size_t limit) {
    const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(m.size, limit));
    auto data = reader.available(m.data_offset, want);
    if (data.size() != want) throw std::runtime_error("RAR member bytes unavailable within the probe budget");
    if (want == m.size && m.has_crc && rar::crc32(data) != m.crc32) throw std::runtime_error("RAR member length or CRC mismatch");
    return data;
}

// What is fetched of a compressed track to read its header: these tracks hardly compress, so the first bytes of
// the result come from the first bytes fetched.
inline constexpr std::size_t rar_packed_probe_bytes = units::kibi{64};

// Whether a track's header can be read: stored, or compressed on its own by a supported algorithm with a
// look-back the decoder accepts.
inline bool rar_header_readable(const rar::Catalog& catalog, const rar::Member& m) {
    if (!rar::alone(catalog, m)) return false;
    return m.stored || (m.dictionary <= rar::dictionary_limit &&
                        rar::unpack_method(catalog.version == rar::Version::rar5, m.unpack_version) != 0);
}

// The first `limit` bytes of a compressed member, decoded from the first bytes of its packed data.
inline std::string rar_compressed_prefix(CatalogZipRange& reader, const rar::Catalog& catalog, const rar::Member& m, std::size_t limit) {
    const auto fetch = static_cast<std::size_t>(std::min<std::uint64_t>(m.packed, rar_packed_probe_bytes));
    const auto packed = reader.available(m.data_offset, fetch);
    if (packed.size() != fetch) throw std::runtime_error("RAR member bytes unavailable within the probe budget");
    const auto want = static_cast<std::size_t>(std::min<std::uint64_t>(m.size, limit));
    std::string decoded;
    std::size_t given = 0;
    (void)rar::unpack_stream(
        rar::unpack_method(catalog.version == rar::Version::rar5, m.unpack_version), m.dictionary, m.size,
        [&](char* to, std::size_t room) {
            const auto count = std::min(room, packed.size() - given);
            packed.copy(to, count, given);
            given += count;
            return count;
        },
        [&](std::string_view piece) {
            decoded.append(piece.substr(0, want - decoded.size()));
            return decoded.size() < want;
        });
    if (decoded.size() != want) throw std::runtime_error("RAR member decode failed within the probe");
    if (want == m.size && rar::crc32(decoded) != m.crc32) throw std::runtime_error("RAR member decode or CRC mismatch");
    return decoded;
}

// A small member whose whole content can be materialized: stored, or compressed in a
// non-solid, unencrypted, single-volume archive with a supported algorithm.
inline bool rar_small_readable(const rar::Catalog& catalog, const rar::Member& m, std::uint64_t limit) {
    if (m.directory || m.encrypted || m.split || !m.has_crc || m.size > limit) return false;
    if (m.stored) return true;
    return !m.solid && !catalog.solid_archive && m.packed <= rar::unpack_limit &&
           rar::unpack_method(catalog.version == rar::Version::rar5, m.unpack_version) != 0;
}

// Whole member bytes (stored slice or bounded in-memory decode), CRC-verified.
inline std::string rar_small_member(CatalogZipRange& reader, const rar::Catalog& catalog, const rar::Member& m) {
    if (m.stored) return rar_stored_prefix(reader, m, static_cast<std::size_t>(m.size));
    const auto packed = reader.available(m.data_offset, static_cast<std::size_t>(m.packed));
    if (packed.size() != m.packed) throw std::runtime_error("RAR member bytes unavailable within the probe budget");
    auto data = rar::unpack(packed, rar::unpack_method(catalog.version == rar::Version::rar5, m.unpack_version), m.size);
    if (!data || rar::crc32(*data) != m.crc32) throw std::runtime_error("RAR member decode or CRC mismatch");
    return std::move(*data);
}

// Archives without a ZIP directory: classify by head bytes (magic, never the name alone) and,
// for RAR, walk headers and report in the same shape as inspect(): shared inventory, header
// probes of stored audio (options.headers) and a stored front cover (options.cover).
inline nlohmann::ordered_json head_probe(CatalogZipRange& reader, std::string_view filename, Options options = {}) {
    const auto head = reader.available(0, head_probe_bytes);
    const auto sniffed = content::sniff(head, filename);
    nlohmann::ordered_json container{{"kind", std::string(content::name(sniffed.kind))},
                   {"evidence", std::string(evidence_name(sniffed.evidence))}};
    if (sniffed.extension_kind != content::Kind::unknown) {
        container["extension"] = std::string(content::name(sniffed.extension_kind));
        container["extension_mismatch"] = sniffed.extension_conflict();
    }
    nlohmann::ordered_json result{{"format", format(head)}, {"container", std::move(container)}};
    if (content::audio(sniffed.kind) && reader.size <= UINT32_MAX) {
        // One audio file, not an archive: a container of one stored member, the file itself, in the same inventory
        // schema as ZIP and RAR, so that it is published and played the same way.
        const auto slash = filename.find_last_of("/\\");
        const auto name = std::string(slash == filename.npos ? filename : filename.substr(slash + 1));
        if (!name.empty()) {
            const auto records = nlohmann::ordered_json::array({{{"filename", name}, {"compress_size", reader.size},
                {"file_size", reader.size}, {"CRC", 0}, {"header_offset", 0}, {"compress_type", 0}, {"flag_bits", 0},
                {"encoding", "utf-8"}}});
            const auto projected = zip_inventory::project(records);
            for (const auto* key : {"members", "audio_members", "audio", "inventory", "member_types", "unknown_suffixes"})
                result[key] = projected.at(key);
            result["artwork"] = projected.at("artwork");
            result["format"] = std::string(content::whole_file_format);
            result["archive_bytes"] = reader.size;
            if (options.headers) {
                result["audio_probes"] = nlohmann::ordered_json::object();
                result["audio_probes"][name] = catalog_audio_prefix(head.substr(0, 4096), zip_inventory::suffix(name), reader.size);
                result["header_probe_pass_complete"] = true;
                result["cue_sheets"] = nlohmann::ordered_json::object();
            }
            result["archive_http"] = stats(reader);
            return result;
        }
    }
    if (sniffed.kind == content::Kind::rar4 || sniffed.kind == content::Kind::rar5) {
        try {
            reader.allow(rar_walk_bytes, rar_walk_requests);
            const auto catalog = rar::walk(
                [&reader](std::uint64_t at, std::size_t n) { return reader.available(at, n); }, reader.size, 4096);
            if (catalog) {
                result["archive_bytes"] = reader.size;
                result["rar"] = rar_summary(*catalog);
                // Same inventory schema as ZIP so publication, census and UI share one shape.
                const auto projected = zip_inventory::project(rar_records(*catalog));
                for (const auto* key : {"members", "audio_members", "audio", "inventory", "member_types", "unknown_suffixes"})
                    result[key] = projected.at(key);
                result["artwork"] = projected.at("artwork");
                const auto usable = [&](const rar::Member& m) { return rar_header_readable(*catalog, m); };
                if (options.headers) {
                    result["audio_probes"] = nlohmann::ordered_json::object();
                    bool complete = catalog->complete;
                    for (const auto& index : projected.at("playable_indices")) {
                        const auto& m = catalog->members.at(index.get<std::size_t>());
                        if (!usable(m)) continue;
                        reader.begin_probe(4096 + 128 * 1024, options.member_requests);
                        try {
                            const auto prefix = m.stored ? rar_stored_prefix(reader, m, 4096)
                                                         : rar_compressed_prefix(reader, *catalog, m, 4096);
                            result["audio_probes"][m.name] = catalog_audio_prefix(
                                prefix, zip_inventory::suffix(m.name), m.size);
                        } catch (const CatalogRangeChanged&) {
                            throw;
                        } catch (const std::runtime_error& error) {
                            result["audio_probes"][m.name] = {{"prefix_status", error.what()}};
                            complete = false;
                        }
                    }
                    result["header_probe_pass_complete"] = complete;
                    // CUE sheets: stored sheets are read directly; compressed ones need the RAR decoder.
                    std::vector<std::string> paths;
                    for (const auto& m : catalog->members) if (!m.directory) paths.push_back(m.name);
                    result["cue_sheets"] = nlohmann::ordered_json::object();
                    for (const auto& m : catalog->members) {
                        if (m.directory || !cue_member(m.name) || m.encrypted) continue;
                        if (m.size > cue::max_text_bytes) { result["cue_sheets"][m.name] = {{"status", "oversized"}}; continue; }
                        if (!rar_small_readable(*catalog, m, cue::max_text_bytes)) {
                            result["cue_sheets"][m.name] = {{"status", m.stored ? "unreadable" : "unsupported compression"}};
                            continue;
                        }
                        reader.begin_probe(cue::max_text_bytes + 8192, options.member_requests);
                        try {
                            result["cue_sheets"][m.name] = cue_json(m.name, rar_small_member(reader, *catalog, m), paths);
                        } catch (const CatalogRangeChanged&) {
                            throw;
                        } catch (const std::runtime_error& error) {
                            result["cue_sheets"][m.name] = {{"status", error.what()}};
                        }
                    }
                }
                if (options.cover) {
                    std::vector<CoverCandidate> eligible;
                    for (std::size_t i = 0; i < catalog->members.size(); ++i) {
                        const auto& m = catalog->members[i];
                        if (rar_small_readable(*catalog, m, options.cover_limit))
                            eligible.push_back({0, static_cast<std::size_t>(m.size), i, m.name});
                    }
                    if (const auto target = front_cover(eligible)) {
                        reader.begin_probe(units::kibi{128}, options.member_requests);
                        try {
                            (void)cover_payload(result, target->name,
                                rar_small_member(reader, *catalog, catalog->members[target->index]),
                                options.cover_limit);
                        } catch (const CatalogRangeChanged&) {
                            throw;
                        } catch (const std::runtime_error&) {
                            // Optional cover must never prevent audio index publication.
                        }
                    }
                }
            }
        } catch (const CatalogRangeChanged&) {
            throw;
        } catch (const std::runtime_error& error) {
            result["rar_error"] = error.what();
        }
    }
    result["archive_http"] = stats(reader);
    return result;
}

inline nlohmann::ordered_json records(const std::vector<ZipCatalogMember>& members) {
    if (members.size() > 32768) throw std::runtime_error("Too many ZIP records");
    std::vector<zip_name::Evidence> evidence;
    evidence.reserve(members.size());
    for (const auto& row : members) evidence.push_back({row.name, row.flags, row.unicode_path, row.bad_unicode_path});
    const auto names = zip_name::resolve(evidence);
    nlohmann::ordered_json result = nlohmann::ordered_json::array();
    for (std::size_t index = 0; index < members.size(); ++index) {
        const auto& row = members[index];
        const auto& name = names[index];
        if (row.name.size() > 4096 || name.name.size() > 4096) throw std::runtime_error("Oversized ZIP filename");
        const auto hex_name = [&] {
            static constexpr char digits[] = "0123456789abcdef";
            std::string hex; hex.reserve(row.name.size() * 2);
            for (const unsigned char byte : row.name) {
                hex.push_back(digits[byte >> 4]);
                hex.push_back(digits[byte & 15]);
            }
            return hex;
        }();
        result.push_back({{"filename", name.name}, {"compress_size", row.packed}, {"file_size", row.size},
            {"CRC", row.crc}, {"header_offset", row.header}, {"compress_type", row.method},
            {"flag_bits", row.flags}, {"raw_name", hex_name}, {"encoding", name.encoding},
            {"name_warning", name.warning}, {"alternate_name", name.alternate}});
    }
    return result;
}

inline std::string catalog_number(std::string_view name, bool root = false) {
    return catalog_filename::hint(name, root);
}

inline void catalog_candidate(nlohmann::ordered_json& evidence, std::string candidate, std::string source, std::string name) {
    if (candidate.empty()) return;
    std::transform(candidate.begin(), candidate.end(), candidate.begin(), [](unsigned char ch) {
        return static_cast<char>(std::toupper(ch));
    });
    if (!evidence.contains(candidate)) evidence[candidate] = nlohmann::ordered_json::array();
    evidence[candidate].push_back({{"source", std::move(source)}, {"name", std::move(name)}});
}

inline std::string filename_from_disposition(std::string_view header) {
    // Untrusted response header: accept only a bounded filename parameter,
    // never treat it as a disk path or interpret unverified charsets.
    if (header.size() > 4096 || header.find_first_of("\r\n\0", 0, 3) != header.npos) return {};
    const auto lower = zip_inventory::ascii_lower(header);
    for (const auto parameter : {std::string_view("filename*=utf-8''"), std::string_view("filename=")}) {
        const auto at = lower.find(parameter);
        if (at == lower.npos) continue;
        auto value = header.substr(at + parameter.size());
        if (parameter == "filename=" && !value.empty() && value.front() == '"') {
            value.remove_prefix(1);
            value = value.substr(0, value.find('"'));
        } else value = value.substr(0, value.find(';'));
        std::string name;
        for (std::size_t i = 0; i < value.size() && name.size() <= 255; ++i) {
            unsigned char ch = static_cast<unsigned char>(value[i]);
            if (parameter != "filename=" && ch == '%' && i + 2 < value.size()) {
                const auto digit = [](char c) -> int { if (c >= '0' && c <= '9') return c-'0';
                    if (c >= 'a' && c <= 'f') return c-'a'+10;
                    if (c >= 'A' && c <= 'F') return c-'A'+10;
                    return -1; };
                const auto hi = digit(value[i+1]), lo = digit(value[i+2]);
                if (hi < 0 || lo < 0) return {};
                ch = static_cast<unsigned char>((hi << 4) | lo); i += 2;
            }
            if (ch < 32 || ch == 127 || ch == '/' || ch == '\\') return {};
            name.push_back(static_cast<char>(ch));
        }
        if (!name.empty() && name.size() <= 255 && zip_name::valid_utf8(name)) return name;
    }
    return {};
}

inline nlohmann::ordered_json stats(const CatalogZipRange& reader) {
    return { {"requests", reader.requests}, {"body_bytes", reader.fetched},
             {"validator", reader.etag.empty() ? (reader.modified.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json("last-modified")) : nlohmann::ordered_json("etag")},
             {"etag", reader.etag.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json(reader.etag)},
             {"last_modified", reader.modified.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json(reader.modified)},
             {"directory_reader", "native"} };
}

// The caller owns the reader and can invoke this for a fixture or a remote
// provider. No SQLite transactions may remain open during this operation.
inline nlohmann::ordered_json inspect(CatalogZipRange& reader, Options options = {}, const Progress& progress = {}) {
    if (options.member_requests < 1 || options.member_requests > 64 || options.cover_limit > units::kibi{96})
        throw std::runtime_error("Invalid ZIP inspection limits");
    nlohmann::ordered_json result{{"archive_bytes", reader.size}, {"format", "zip"}};
    const auto source = records(reader.rows);
    const auto projected = zip_inventory::project(source);
    for (const auto* key : {"members", "audio_members", "audio", "inventory", "member_types", "unknown_suffixes"})
        result[key] = projected.at(key);
    result["sidecar_candidates"] = nlohmann::ordered_json::array();
    for (const auto& index : projected.at("sidecar_candidates"))
        result["sidecar_candidates"].push_back(source.at(index.get<std::size_t>()).at("filename"));
    result["sidecars"] = nlohmann::ordered_json::array();
    result["catalog_id_candidates"] = nlohmann::ordered_json::array();
    auto evidence = nlohmann::ordered_json::object();
    for (const auto& root : projected.at("roots")) {
        auto name = root.get<std::string>();
        catalog_candidate(evidence, catalog_number(name, true), "zip_root", name);
    }
    // Lightweight sidecar reads happen only for explicit whole-directory
    // inspection, not the normal directory-only playback indexing path.
    if (options.headers) {
        result["artwork"] = projected.at("artwork");
        result["audio_probes"] = nlohmann::ordered_json::object();
        bool complete = true;
        // Important: each probe receives a separate allowance, so the first
        // huge member cannot starve later tracks of network budget.
        for (const auto& index : projected.at("playable_indices")) {
            const auto at = index.get<std::size_t>();
            const auto& row = reader.rows.at(at);
            const auto& name = source.at(at).at("filename").get_ref<const std::string&>();
            if ((row.flags & 1) || (row.method != 0 && row.method != 8)) continue;
            // A header an earlier pass read is kept. Only headers that were read are ever handed to `learned`.
            if (progress.known && progress.known->is_object()) {
                if (const auto kept = progress.known->find(name); kept != progress.known->end() && kept->is_object()) {
                    result["audio_probes"][name] = *kept;
                    continue;
                }
            }
            if (progress.stop.stop_requested()) throw Stopped();
            reader.begin_probe(4096 + 128 * 1024, options.member_requests);
            try {
                const auto prefix = reader.member(row.header, 4096);
                const auto extension = zip_inventory::suffix(zip_inventory::path_slashes(name));
                result["audio_probes"][name] = catalog_audio_prefix(prefix, extension, row.size);
                if (progress.learned) progress.learned(name, result["audio_probes"][name]);
            } catch (const CatalogRangeChanged&) {
                throw;
            } catch (const std::runtime_error& error) {
                result["audio_probes"][name] = {{"prefix_status", error.what()}};
                complete = false;
            }
        }
        result["header_probe_pass_complete"] = complete;
        // CUE sheets (stored or DEFLATE): bounded text, parsed and resolved against member paths.
        std::vector<std::string> paths;
        for (const auto& item : source) {
            const auto& path = item.at("filename").get_ref<const std::string&>();
            if (!path.ends_with('/')) paths.push_back(path);
        }
        result["cue_sheets"] = nlohmann::ordered_json::object();
        for (std::size_t at = 0; at < source.size(); ++at) {
            const auto& row = reader.rows.at(at);
            const auto& name = source.at(at).at("filename").get_ref<const std::string&>();
            if (name.ends_with('/') || !cue_member(name) || (row.flags & 1)) continue;
            if (row.method != 0 && row.method != 8) { result["cue_sheets"][name] = {{"status", "unsupported method"}}; continue; }
            if (row.size > cue::max_text_bytes) { result["cue_sheets"][name] = {{"status", "oversized"}}; continue; }
            reader.begin_probe(cue::max_text_bytes + 8192, options.member_requests);
            try {
                result["cue_sheets"][name] = cue_json(name, reader.member(row.header, cue::max_text_bytes), paths);
            } catch (const CatalogRangeChanged&) {
                throw;
            } catch (const std::runtime_error& error) {
                result["cue_sheets"][name] = {{"status", error.what()}};
            }
        }
    }
    if (options.cover) {
        result["artwork"] = projected.at("artwork");
        // Artwork candidate selection and payload extraction must remain in
        // the same bounded native context. Return binary as hex to the caller.
        std::vector<CoverCandidate> eligible;
        for (std::size_t i = 0; i < source.size(); ++i) {
            const auto& row = reader.rows[i];
            if ((row.flags & 1) || (row.method != 0 && row.method != 8) || row.size > options.cover_limit) continue;
            eligible.push_back({0, static_cast<std::size_t>(row.size), i, source.at(i).at("filename").get<std::string>()});
        }
        if (const auto target = front_cover(eligible)) {
            reader.begin_probe(units::kibi{128}, options.member_requests);
            try {
                (void)cover_payload(result, target->name,
                    reader.member(reader.rows.at(target->index).header, options.cover_limit + 1), options.cover_limit);
            } catch (const std::runtime_error&) {
                // Optional cover must never prevent audio index publication.
            }
        }
    }
    for (auto it = evidence.begin(); it != evidence.end(); ++it)
        result["catalog_id_candidates"].push_back(it.key());
    result["catalog_id_candidate_evidence"] = std::move(evidence);
    result["archive_http"] = stats(reader);
    return result;
}

} // namespace doujin::archive_inspection
