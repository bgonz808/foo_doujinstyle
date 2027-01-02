#pragma once
// Content-first kind detection plus the small registries that route on it.
// Magic decides; weak magic (MPEG frame sync) needs no extension; the file
// extension only fills in when the bytes are inconclusive, and a disagreement
// is reported rather than silently trusted. Archive host-reader types and
// decoder startup policies are table data here, not call-site literals.
#include "mp3_prefix.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace doujin::content {

enum class Kind : std::uint8_t {
    unknown, flac, wave, ogg, mp4, mp3, aac_adts, aiff, ape, wavpack, tta,
    zip, rar4, rar5, seven_zip, gzip, jpeg, png,
};
enum class Evidence : std::uint8_t { none, extension, weak_magic, magic };

struct Sniffed {
    Kind kind = Kind::unknown;
    Evidence evidence = Evidence::none;
    Kind extension_kind = Kind::unknown;
    bool extension_conflict() const {
        return evidence >= Evidence::weak_magic && extension_kind != Kind::unknown && extension_kind != kind;
    }
};

struct Signature { Kind kind; std::size_t offset; std::string_view bytes; std::size_t also_at; std::string_view also; };
inline constexpr Signature signatures[] = {
    {Kind::flac, 0, "fLaC", 0, {}},
    {Kind::wave, 0, "RIFF", 8, "WAVE"},
    {Kind::wave, 0, "RF64", 8, "WAVE"},
    {Kind::ogg, 0, "OggS", 0, {}},
    {Kind::mp4, 4, "ftyp", 0, {}},
    {Kind::aiff, 0, "FORM", 8, "AIFF"},
    {Kind::aiff, 0, "FORM", 8, "AIFC"},
    {Kind::ape, 0, "MAC ", 0, {}},
    {Kind::wavpack, 0, "wvpk", 0, {}},
    {Kind::tta, 0, "TTA1", 0, {}},
    {Kind::zip, 0, "PK\x03\x04", 0, {}},
    {Kind::rar5, 0, std::string_view("Rar!\x1a\x07\x01\x00", 8), 0, {}},
    {Kind::rar4, 0, std::string_view("Rar!\x1a\x07\x00", 7), 0, {}},
    {Kind::seven_zip, 0, "7z\xbc\xaf\x27\x1c", 0, {}},
    {Kind::gzip, 0, "\x1f\x8b", 0, {}},
    {Kind::jpeg, 0, "\xff\xd8\xff", 0, {}},
    {Kind::png, 0, "\x89PNG\r\n\x1a\n", 0, {}},
};

struct Extension { std::string_view suffix; Kind kind; };
inline constexpr Extension extensions[] = {
    {".flac", Kind::flac}, {".wav", Kind::wave}, {".ogg", Kind::ogg}, {".oga", Kind::ogg}, {".opus", Kind::ogg},
    {".m4a", Kind::mp4}, {".mp4", Kind::mp4}, {".aac", Kind::aac_adts}, {".mp3", Kind::mp3},
    {".aif", Kind::aiff}, {".aiff", Kind::aiff}, {".ape", Kind::ape}, {".wv", Kind::wavpack}, {".tta", Kind::tta},
    {".zip", Kind::zip}, {".rar", Kind::rar5}, {".7z", Kind::seven_zip}, {".gz", Kind::gzip},
    {".jpg", Kind::jpeg}, {".jpeg", Kind::jpeg}, {".png", Kind::png},
};

// Host archive reader type (archive_impl::g_make_unpack_path), outer path suffix, catalog
// "format" vocabulary, and whether the catalog keeps a member inventory for the format
// (header probes, covers, re-probe planning and publication of playable references).
struct ArchiveFormat {
    std::string_view unpack_type, outer_suffix, catalog_format;
    Kind kind;
    bool publishable;
    // The component reads members at places it keeps. Without, only foobar2000's archive unpacker reads the format.
    bool member_places;
};
inline constexpr ArchiveFormat archive_formats[] = {
    {"zip", ".zip", "zip", Kind::zip, true, true}, {"rar", ".rar", "rar", Kind::rar4, true, true},
    {"rar", ".rar", "rar", Kind::rar5, true, true}, {"7z", ".7z", "7z", Kind::seven_zip, false, false},
};

// Raised whenever a build reads a format or a host's files that builds before it could not: an inspection that
// found nothing to publish is made again by a build whose number differs from the one kept with it.
inline constexpr int reader_set = 2;
// Where the archive unpacker is sent for an archive at a link: an address of ours, so its reads go through our session.
inline constexpr std::string_view unpacker_address_prefix = "doujinarchive://";

// A download that is one audio file, not an archive, is kept as a container of one member: the file itself.
inline constexpr std::string_view whole_file_format = "file";
// A host's folder of files is kept as a container whose members are those files, each at its own address.
inline constexpr std::string_view host_folder_format = "folder";
inline bool audio(Kind kind) { return kind >= Kind::flac && kind <= Kind::tta; }

inline bool publishable_catalog_format(std::string_view format) {
    if (format == whole_file_format || format == host_folder_format) return true;
    for (const auto& entry : archive_formats) if (entry.publishable && entry.catalog_format == format) return true;
    return false;
}

namespace detail {
inline std::string publishable_list(char open, char quote, char close) {
    std::string out(1, open);
    for (const auto& format : archive_formats) {
        if (!format.publishable) continue;
        const auto quoted = std::string(1, quote) + std::string(format.catalog_format) + quote;
        if (out.find(quoted) != std::string::npos) continue;
        if (out.size() > 1) out += ',';
        out += quoted;
    }
    for (const auto format : {whole_file_format, host_folder_format}) {
        out += ',';
        out += quote;
        out += format;
        out += quote;
    }
    return out + close;
}
}  // namespace detail

// JSON array of catalog formats with member inventories, e.g. ["zip","rar"] (bound as a parameter).
inline std::string publishable_catalog_formats_json() { return detail::publishable_list('[', '"', ']'); }
// SQL list literal, e.g. ('zip','rar'); values are compile-time registry constants, never input.
inline std::string publishable_catalog_formats_sql() { return detail::publishable_list('(', '\'', ')'); }

// Decoder startup policy by content kind; the I/O budget itself is generic (DecoderIoBudget).
inline std::string_view name(Kind kind) {
    constexpr std::string_view names[] = {"unknown", "flac", "wave", "ogg", "mp4", "mp3", "aac_adts", "aiff", "ape",
        "wavpack", "tta", "zip", "rar4", "rar5", "7z", "gzip", "jpeg", "png"};
    return names[static_cast<std::size_t>(kind)];
}

inline const ArchiveFormat* archive_format(Kind kind) {
    for (const auto& format : archive_formats) if (format.kind == kind) return &format;
    return nullptr;
}

// The archive format an outer address ends with, and the one the catalog names: none for any other.
inline const ArchiveFormat* archive_format_of_address(std::string_view address) {
    for (const auto& format : archive_formats)
        if (address.size() > format.outer_suffix.size() && address.ends_with(format.outer_suffix)) return &format;
    return nullptr;
}
inline const ArchiveFormat* archive_format_named(std::string_view name) {
    for (const auto& format : archive_formats) if (format.catalog_format == name) return &format;
    return nullptr;
}

inline Kind kind_from_extension(std::string_view filename) {
    const auto base = filename.substr(filename.find_last_of("/\\") == filename.npos ? 0 : filename.find_last_of("/\\") + 1);
    const auto dot = base.rfind('.');
    if (dot == base.npos) return Kind::unknown;
    const auto suffix = base.substr(dot);
    for (const auto& entry : extensions) {
        if (entry.suffix.size() != suffix.size()) continue;
        bool same = true;
        for (std::size_t i = 0; same && i < suffix.size(); ++i) {
            const auto c = suffix[i];
            same = (c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c) == entry.suffix[i];
        }
        if (same) return entry.kind;
    }
    return Kind::unknown;
}

inline std::size_t id3v2_end(std::string_view data) {
    if (data.size() < 10 || !data.starts_with("ID3") || data[3] < 2 || data[3] > 4) return 0;
    std::size_t size = 0;
    for (int i = 6; i < 10; ++i) {
        const auto byte = static_cast<unsigned char>(data[i]);
        if (byte & 0x80) return 0;
        size = (size << 7) | byte;
    }
    return 10 + size + ((data[3] == 4 && (data[5] & 0x10)) ? 10 : 0);
}

inline Sniffed sniff(std::string_view prefix, std::string_view filename) {
    Sniffed out;
    out.extension_kind = kind_from_extension(filename);
    for (const auto& sig : signatures) {
        if (prefix.size() < sig.offset + sig.bytes.size() || prefix.substr(sig.offset, sig.bytes.size()) != sig.bytes) continue;
        if (!sig.also.empty() && (prefix.size() < sig.also_at + sig.also.size() ||
                                  prefix.substr(sig.also_at, sig.also.size()) != sig.also)) continue;
        out.kind = sig.kind;
        out.evidence = Evidence::magic;
        return out;
    }
    // MPEG audio: two consecutive valid Layer III frames (after any ID3v2 tag) is magic;
    // a tag whose frames lie beyond the probe, or a single frame, is weak magic.
    const auto tag_end = id3v2_end(prefix);
    // FLAC behind an ID3v2 tag is FLAC.
    if (tag_end && tag_end < prefix.size() && prefix.substr(tag_end).starts_with("fLaC")) {
        out.kind = Kind::flac;
        out.evidence = Evidence::magic;
        return out;
    }
    if (tag_end && tag_end >= prefix.size()) {
        out.kind = Kind::mp3;
        out.evidence = Evidence::weak_magic;
        return out;
    }
    if (const auto first = mpeg_layer3_frame(prefix.substr(tag_end))) {
        out.kind = Kind::mp3;
        const auto next = tag_end + first->bytes;
        out.evidence = next < prefix.size() && mpeg_layer3_frame(prefix.substr(next)) ? Evidence::magic : Evidence::weak_magic;
        return out;
    }
    if (tag_end) {
        out.kind = Kind::mp3;
        out.evidence = Evidence::weak_magic;
        return out;
    }
    if (out.extension_kind != Kind::unknown) {
        out.kind = out.extension_kind;
        out.evidence = Evidence::extension;
    }
    return out;
}

}  // namespace doujin::content
