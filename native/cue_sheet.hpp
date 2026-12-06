#pragma once
// Bounded CUE sheet reader for archive indexing. Times are CD frames (1/75 s) so ranges are
// independent of the decoded sample rate. Malformed sheets are rejected, never guessed.
#include "zip_name_resolution.hpp"
#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>
#include "units.hpp"

namespace doujin::cue {

inline constexpr std::size_t max_text_bytes = doujin::kib(64);
inline constexpr unsigned max_tracks = 99;

struct Track {
    unsigned number = 0;
    std::uint64_t start = 0;  // INDEX 01 in CD frames from the start of its FILE
    std::string title, performer, songwriter, isrc;
};
struct File {
    std::string name;
    std::vector<Track> tracks;
};
struct Sheet {
    std::string title, performer, songwriter, genre, date, catalog, comment, disc_id;
    unsigned disc_number = 0, total_discs = 0;
    std::vector<File> files;
};
struct Decoded {
    std::string text, encoding;
};

// Line-wise decoding (the name validators reject control characters): CR and tabs are
// normalized away, each line must be UTF-8, else every line must convert from CP932.
inline std::optional<Decoded> decode(std::string_view raw) {
    if (raw.size() > max_text_bytes) return std::nullopt;
    if (raw.starts_with("\xef\xbb\xbf")) raw.remove_prefix(3);
    if (raw.empty()) return std::nullopt;
    std::vector<std::string> lines;
    while (true) {
        const auto end = raw.find('\n');
        std::string line(raw.substr(0, end));
        if (!line.empty() && line.back() == '\r') line.pop_back();
        for (auto& c : line) if (c == '\t') c = ' ';
        lines.push_back(std::move(line));
        if (end == raw.npos) break;
        raw.remove_prefix(end + 1);
    }
    const auto join = [&](const std::vector<std::string>& parts) {
        std::string out;
        for (std::size_t i = 0; i < parts.size(); ++i) out += (i ? "\n" : "") + parts[i];
        return out;
    };
    if (std::all_of(lines.begin(), lines.end(), [](const auto& line) { return zip_name::valid_utf8(line); }))
        return Decoded{join(lines), "utf-8"};
    std::vector<std::string> converted;
    for (const auto& line : lines) {
        if (line.empty() || zip_name::is_ascii(line)) { converted.push_back(line); continue; }
        auto sjis = zip_name::decode_cp932(line);
        if (!sjis) return std::nullopt;
        converted.push_back(std::move(*sjis));
    }
    return Decoded{join(converted), "cp932"};
}

namespace detail {
inline bool space(char c) { return c == ' ' || c == '\t'; }

// Splits one line into tokens; quoted tokens keep spaces and accept \" escapes.
inline std::optional<std::vector<std::string>> tokens(std::string_view line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && space(line[i])) ++i;
        if (i == line.size()) break;
        std::string token;
        if (line[i] == '"') {
            ++i;
            bool closed = false;
            while (i < line.size()) {
                if (line[i] == '\\' && i + 1 < line.size() && line[i + 1] == '"') { token += '"'; i += 2; continue; }
                if (line[i] == '"') { closed = true; ++i; break; }
                token += line[i++];
            }
            if (!closed) return std::nullopt;
        } else {
            while (i < line.size() && !space(line[i])) token += line[i++];
        }
        out.push_back(std::move(token));
        if (out.size() > 16) return std::nullopt;
    }
    return out;
}

inline std::optional<unsigned> number(std::string_view text, unsigned limit) {
    if (text.empty() || text.size() > 6) return std::nullopt;
    unsigned value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<unsigned>(c - '0');
    }
    if (value > limit) return std::nullopt;
    return value;
}

// mm:ss:ff -> frames; minutes may exceed 99 for long images.
inline std::optional<std::uint64_t> frames(std::string_view text) {
    const auto first = text.find(':');
    const auto second = first == text.npos ? text.npos : text.find(':', first + 1);
    if (second == text.npos || text.find(':', second + 1) != text.npos) return std::nullopt;
    const auto minutes = number(text.substr(0, first), 9999);
    const auto seconds = number(text.substr(first + 1, second - first - 1), 59);
    const auto frame = number(text.substr(second + 1), 74);
    if (!minutes || !seconds || !frame) return std::nullopt;
    return (static_cast<std::uint64_t>(*minutes) * 60 + *seconds) * 75 + *frame;
}

inline std::string upper(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
}
}  // namespace detail

inline std::optional<Sheet> parse(std::string_view text) {
    using namespace detail;
    if (text.size() > max_text_bytes) return std::nullopt;
    Sheet sheet;
    std::optional<std::string> file;        // FILE in effect
    std::optional<Track> pending;           // TRACK awaiting its INDEX 01
    unsigned last_number = 0, count = 0;
    // Track fields may follow INDEX 01; before the first TRACK they describe the sheet.
    const auto current = [&]() -> Track* {
        if (pending) return &*pending;
        if (!count) return nullptr;
        return &sheet.files.back().tracks.back();
    };
    while (!text.empty()) {
        const auto end = text.find('\n');
        auto line = text.substr(0, end);
        text = end == text.npos ? std::string_view{} : text.substr(end + 1);
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
        const auto parts = tokens(line);
        if (!parts) return std::nullopt;
        if (parts->empty()) continue;
        const auto command = upper((*parts)[0]);
        const auto arg = [&](std::size_t i) -> std::string { return i < parts->size() ? (*parts)[i] : std::string(); };
        if (command == "REM") {
            const auto key = upper(arg(1));
            const auto value = arg(2);
            if (key == "GENRE") sheet.genre = value;
            else if (key == "DATE") sheet.date = value;
            else if (key == "COMMENT") sheet.comment = value;
            else if (key == "DISCID") sheet.disc_id = value;
            else if (key == "DISCNUMBER") { if (const auto n = number(value, 99)) sheet.disc_number = *n; }
            else if (key == "TOTALDISCS") { if (const auto n = number(value, 99)) sheet.total_discs = *n; }
        } else if (command == "FILE") {
            if (parts->size() < 2 || arg(1).empty() || arg(1).size() > 1024) return std::nullopt;
            file = arg(1);
        } else if (command == "TRACK") {
            if (!file || pending) return std::nullopt;  // a TRACK without INDEX 01 is malformed
            const auto n = number(arg(1), max_tracks);
            if (!n || *n == 0 || *n <= last_number || ++count > max_tracks) return std::nullopt;
            last_number = *n;
            pending = Track{};
            pending->number = *n;
        } else if (command == "INDEX") {
            if (!pending || !file) return std::nullopt;
            const auto index = number(arg(1), 99);
            const auto at = frames(arg(2));
            if (!index || !at) return std::nullopt;
            if (*index != 1) continue;  // pregap (00) and sub-indexes do not move the track start
            pending->start = *at;
            if (sheet.files.empty() || sheet.files.back().name != *file) sheet.files.push_back({*file, {}});
            auto& tracks = sheet.files.back().tracks;
            if (!tracks.empty() && tracks.back().start >= pending->start) return std::nullopt;
            tracks.push_back(std::move(*pending));
            pending.reset();
        } else if (command == "TITLE" || command == "PERFORMER" || command == "SONGWRITER") {
            if (arg(1).size() > 1024) return std::nullopt;
            auto* track = current();
            auto& field = command == "TITLE" ? (track ? track->title : sheet.title)
                        : command == "PERFORMER" ? (track ? track->performer : sheet.performer)
                        : (track ? track->songwriter : sheet.songwriter);
            field = arg(1);
        } else if (command == "ISRC") {
            if (auto* track = current()) track->isrc = arg(1);
        } else if (command == "CATALOG") {
            sheet.catalog = arg(1);
        }
        // FLAGS, PREGAP, POSTGAP, CDTEXTFILE and unknown commands carry no playback range.
    }
    if (pending || sheet.files.empty()) return std::nullopt;
    return sheet;
}

namespace detail {
inline std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& c : out) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    return out;
}
inline bool audio_suffix(std::string_view lower_name) {
    for (const auto* suffix : {".flac", ".wav", ".ape", ".wv", ".tta", ".tak", ".m4a", ".mp3", ".ogg", ".opus", ".aif", ".aiff"})
        if (lower_name.ends_with(suffix)) return true;
    return false;
}
inline std::string_view stem(std::string_view path) {
    const auto dot = path.find_last_of('.');
    const auto slash = path.find_last_of('/');
    return dot == path.npos || (slash != path.npos && dot < slash) ? path : path.substr(0, dot);
}
}  // namespace detail

// Resolves a FILE name against archive member paths, relative to the sheet's directory:
// exact, then ASCII case-insensitive, then the same stem with an audio extension.
inline std::optional<std::string> resolve(std::string_view cue_path, std::string_view file_name,
                                          const std::vector<std::string>& members) {
    std::string name(file_name);
    for (auto& c : name) if (c == '\\') c = '/';
    if (name.empty() || name.front() == '/' || name.find(':') != name.npos) return std::nullopt;
    for (std::size_t at = 0; at <= name.size();) {
        const auto next = name.find('/', at);
        const auto part = std::string_view(name).substr(at, next == name.npos ? name.npos : next - at);
        if (part == ".." || part == "." || part.empty()) return std::nullopt;
        if (next == name.npos) break;
        at = next + 1;
    }
    const auto slash = cue_path.find_last_of('/');
    const auto wanted = (slash == cue_path.npos ? std::string() : std::string(cue_path.substr(0, slash + 1))) + name;
    for (const auto& member : members) if (member == wanted) return member;
    const auto folded = detail::lower(wanted);
    std::optional<std::string> found;
    for (const auto& member : members) {
        if (detail::lower(member) != folded) continue;
        if (found) return std::nullopt;  // ambiguous
        found = member;
    }
    if (found) return found;
    const auto wanted_stem = std::string(detail::stem(folded));
    for (const auto& member : members) {
        const auto lowered = detail::lower(member);
        if (!detail::audio_suffix(lowered) || detail::stem(lowered) != wanted_stem) continue;
        if (found) return std::nullopt;
        found = member;
    }
    return found;
}

}  // namespace doujin::cue
