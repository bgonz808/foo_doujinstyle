#pragma once
// Bounded RAR4/RAR5 header walk for remote inventory. Reads headers only and
// never decompresses. RAR has no central directory, so each header is fetched
// in place through the caller's budgeted range reader. Every header CRC is
// verified; corrupt, truncated or out-of-bounds structures fail closed.
// Store/compress, algorithm version, dictionary and the "continue previous
// dictionary" (solid) bit are per-file properties in both formats.
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "units.hpp"

namespace doujin::rar {

enum class Version : std::uint8_t { rar4, rar5 };

struct Member {
    std::string name;  // UTF-8 when decodable, '/' separators
    std::string name_encoding;  // "utf-8", "rar4-unicode" or "oem"
    std::uint64_t header_offset = 0, header_size = 0, data_offset = 0, packed = 0, size = 0;
    std::uint32_t crc32 = 0;
    bool has_crc = false, stored = false, directory = false, encrypted = false, split = false, solid = false;
    unsigned method = 0;  // RAR4 0x30..0x35, RAR5 0..5 (0 = store)
    unsigned unpack_version = 0;
    std::uint64_t dictionary = 0;  // bytes the unpacker looks back over; 0 for a directory
    // RAR5 archives made with BLAKE2 checksums carry no CRC32: the first four bytes of the file's BLAKE2sp hash
    // then tell one version of the file from another.
    bool has_blake2 = false;
    std::uint32_t blake2_head = 0;
};

struct Catalog {
    Version version = Version::rar4;
    bool solid_archive = false, encrypted_headers = false, volume = false;
    // False when the reader stopped supplying bytes inside the declared archive size
    // (range budget or window exhausted): members holds everything seen until then.
    bool complete = true;
    std::vector<Member> members;
};

// What tells one version of a member from another: its CRC32, or the head of its BLAKE2sp hash.
inline std::uint32_t identity(const Member& m) { return m.has_crc ? m.crc32 : m.blake2_head; }

// Whether a member can be read on its own, from its own bytes alone: a whole file with a checksum, not
// encrypted, and not continuing another member's dictionary.
inline bool alone(const Catalog& catalog, const Member& m) {
    if (m.directory || m.encrypted || m.split) return false;
    // A stored file is read as it lies, so a hash to tell it by is enough; a decoded one must be checked.
    if (m.stored) return m.has_crc || m.has_blake2;
    return m.has_crc && !m.solid && !catalog.solid_archive;
}

// Returns up to `length` bytes at `offset`. A short result inside the declared archive
// size means the bytes are unavailable to this caller (budget), not that the archive ends.
using Read = std::function<std::string(std::uint64_t offset, std::size_t length)>;

inline std::uint32_t crc32(std::string_view data, std::uint32_t crc = 0) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; auto& entry : t) {
            std::uint32_t c = i++;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            entry = c;
        }
        return t;
    }();
    crc = ~crc;
    for (const unsigned char byte : data) crc = table[(crc ^ byte) & 0xff] ^ (crc >> 8);
    return ~crc;
}

namespace detail {
inline constexpr std::size_t first_read = 4096;
inline constexpr std::uint64_t max_rar5_header = units::mebi{2};

[[noreturn]] inline void fail(const char* message) { throw std::runtime_error(message); }

inline std::uint64_t le(std::string_view bytes, std::size_t at, unsigned width) {
    if (at + width > bytes.size()) fail("RAR header field out of bounds");
    std::uint64_t value = 0;
    for (unsigned i = 0; i < width; ++i) value |= std::uint64_t(static_cast<unsigned char>(bytes[at + i])) << (8 * i);
    return value;
}

inline std::uint64_t vint(std::string_view bytes, std::size_t& at) {
    std::uint64_t value = 0;
    for (unsigned shift = 0; shift < 70; shift += 7) {
        if (at >= bytes.size()) fail("RAR5 variable integer out of bounds");
        const auto byte = static_cast<unsigned char>(bytes[at++]);
        value |= std::uint64_t(byte & 0x7f) << shift;
        if (!(byte & 0x80)) return value;
    }
    fail("RAR5 variable integer too long");
}

inline void append_utf8(std::string& out, std::uint32_t cp) {
    if (cp < 0x80) out += static_cast<char>(cp);
    else if (cp < 0x800) { out += static_cast<char>(0xC0 | (cp >> 6)); out += static_cast<char>(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

inline std::string utf16_to_utf8(const std::u16string& units) {
    std::string out;
    for (std::size_t i = 0; i < units.size(); ++i) {
        std::uint32_t cp = units[i];
        if (cp >= 0xD800 && cp <= 0xDBFF && i + 1 < units.size() && units[i + 1] >= 0xDC00 && units[i + 1] <= 0xDFFF)
            cp = 0x10000 + ((cp - 0xD800) << 10) + (units[++i] - 0xDC00);
        else if (cp >= 0xD800 && cp <= 0xDFFF) cp = 0xFFFD;
        append_utf8(out, cp);
    }
    return out;
}

// RAR 3.x/4.x encoded Unicode name: OEM name bytes, NUL, then a compact
// encoding that reuses a high byte and copies or adjusts OEM characters.
inline std::string rar4_unicode_name(std::string_view oem, std::string_view enc) {
    std::u16string out;
    constexpr std::size_t max_units = 4096;
    if (enc.empty()) return std::string(oem);
    std::size_t at = 0;
    const unsigned high = static_cast<unsigned char>(enc[at++]);
    unsigned flags = 0;
    int bits = 0;
    const auto byte = [&](std::size_t i) { return static_cast<unsigned>(static_cast<unsigned char>(enc[i])); };
    const auto oem_at = [&](std::size_t i) { return i < oem.size() ? static_cast<unsigned>(static_cast<unsigned char>(oem[i])) : 0u; };
    bool stop = false;
    while (!stop && at < enc.size() && out.size() < max_units) {
        if (bits == 0) { flags = byte(at++); bits = 8; }
        switch (flags >> 6) {
        case 0:
            if (at >= enc.size()) { stop = true; break; }
            out.push_back(static_cast<char16_t>(byte(at++)));
            break;
        case 1:
            if (at >= enc.size()) { stop = true; break; }
            out.push_back(static_cast<char16_t>(byte(at++) + (high << 8)));
            break;
        case 2:
            if (at + 1 >= enc.size()) { stop = true; break; }
            out.push_back(static_cast<char16_t>(byte(at) + (byte(at + 1) << 8)));
            at += 2;
            break;
        default: {
            if (at >= enc.size()) { stop = true; break; }
            unsigned length = byte(at++);
            if (length & 0x80) {
                if (at >= enc.size()) { stop = true; break; }
                const unsigned correction = byte(at++);
                for (length = (length & 0x7f) + 2; length > 0 && out.size() < max_units; --length)
                    out.push_back(static_cast<char16_t>(((oem_at(out.size()) + correction) & 0xff) + (high << 8)));
            } else {
                for (length += 2; length > 0 && out.size() < max_units; --length)
                    out.push_back(static_cast<char16_t>(oem_at(out.size())));
            }
            break;
        }
        }
        flags = (flags << 2) & 0xff;
        bits -= 2;
    }
    while (!out.empty() && out.back() == 0) out.pop_back();
    return utf16_to_utf8(out);
}

inline bool valid_utf8(std::string_view s) {
    for (std::size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const std::size_t n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!n || i + n > s.size()) return false;
        for (std::size_t k = 1; k < n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return false;
        i += n;
    }
    return true;
}

inline std::string slashes(std::string name) {
    for (auto& c : name) if (c == '\\') c = '/';
    return name;
}

// Empty result: the reader cannot supply the whole header (caller marks the catalog incomplete).
inline std::string read_exact(const Read& read, std::uint64_t at, std::size_t length, const std::string& first) {
    if (first.size() >= length) return first.substr(0, length);
    auto full = read(at, length);
    if (full.size() < length) return {};
    return full;
}

inline void check_member_bounds(const Member& m, std::uint64_t size) {
    if (m.data_offset > size || m.packed > size - m.data_offset) fail("RAR member data exceeds archive");
}

inline Catalog walk4(const Read& read, std::uint64_t size, std::size_t max_members) {
    Catalog cat;
    cat.version = Version::rar4;
    std::uint64_t pos = 7;
    for (std::size_t guard = 0; pos < size; ++guard) {
        if (guard > 4 * max_members + 1024) fail("RAR4 header walk exceeded its block limit");
        auto first = read(pos, static_cast<std::size_t>(std::min<std::uint64_t>(first_read, size - pos)));
        if (first.size() < std::min<std::uint64_t>(7, size - pos)) { cat.complete = false; return cat; }
        if (first.size() < 7) fail("RAR header truncated");
        const auto crc = static_cast<std::uint16_t>(le(first, 0, 2));
        const auto type = static_cast<unsigned>(static_cast<unsigned char>(first[2]));
        const auto flags = static_cast<unsigned>(le(first, 3, 2));
        const auto hsize = static_cast<std::size_t>(le(first, 5, 2));
        if (hsize < 7 || hsize > size - pos) fail("RAR4 header size out of bounds");
        const auto header = read_exact(read, pos, hsize, first);
        if (header.empty()) { cat.complete = false; return cat; }
        if ((crc32(std::string_view(header).substr(2)) & 0xffff) != crc) fail("RAR4 header CRC mismatch");
        std::uint64_t add = 0;
        if (type == 0x73) {
            cat.volume = flags & 0x0001;
            cat.solid_archive = flags & 0x0008;
            if (flags & 0x0080) { cat.encrypted_headers = true; return cat; }
        } else if (type == 0x74 || type == 0x7a) {
            if (hsize < 32) fail("RAR4 file header too small");
            std::uint64_t packed = le(header, 7, 4), unpacked = le(header, 11, 4);
            std::size_t name_at = 32;
            if (flags & 0x0100) {
                if (hsize < 40) fail("RAR4 large file header too small");
                packed |= le(header, 32, 4) << 32;
                unpacked |= le(header, 36, 4) << 32;
                name_at = 40;
            }
            const auto name_size = static_cast<std::size_t>(le(header, 26, 2));
            if (name_at + name_size > hsize) fail("RAR4 file name out of bounds");
            add = packed;
            if (type == 0x74) {
                if (cat.members.size() >= max_members) fail("Too many RAR members");
                Member m;
                const auto raw = std::string_view(header).substr(name_at, name_size);
                if (flags & 0x0200) {
                    const auto nul = raw.find('\0');
                    if (nul == raw.npos) { m.name = std::string(raw); m.name_encoding = "utf-8"; }
                    else { m.name = rar4_unicode_name(raw.substr(0, nul), raw.substr(nul + 1)); m.name_encoding = "rar4-unicode"; }
                } else {
                    m.name = std::string(raw);
                    m.name_encoding = valid_utf8(raw) ? "utf-8" : "oem";
                }
                m.name = slashes(std::move(m.name));
                m.header_offset = pos;
                m.header_size = hsize;
                m.data_offset = pos + hsize;
                m.packed = packed;
                m.size = unpacked;
                m.crc32 = static_cast<std::uint32_t>(le(header, 16, 4));
                m.has_crc = true;
                m.unpack_version = static_cast<unsigned char>(header[24]);
                m.method = static_cast<unsigned char>(header[25]);
                m.stored = m.method == 0x30;
                m.directory = (flags & 0x00E0) == 0x00E0;
                m.encrypted = flags & 0x0004;
                m.split = flags & 0x0003;
                m.solid = flags & 0x0010;
                if (!m.directory) m.dictionary = units::kibi{64} << ((flags >> 5) & 0x7);
                check_member_bounds(m, size);
                cat.members.push_back(std::move(m));
            }
        } else if (flags & 0x8000) {
            if (hsize < 11) fail("RAR4 long block too small");
            add = le(header, 7, 4);
        }
        if (type == 0x7b) break;
        if (add > size - pos - hsize) fail("RAR4 block data exceeds archive");
        pos += hsize + add;
    }
    return cat;
}

inline Catalog walk5(const Read& read, std::uint64_t size, std::size_t max_members) {
    Catalog cat;
    cat.version = Version::rar5;
    std::uint64_t pos = 8;
    for (std::size_t guard = 0; pos < size; ++guard) {
        if (guard > 4 * max_members + 1024) fail("RAR5 header walk exceeded its block limit");
        auto first = read(pos, static_cast<std::size_t>(std::min<std::uint64_t>(first_read, size - pos)));
        if (first.size() < std::min<std::uint64_t>(6, size - pos)) { cat.complete = false; return cat; }
        if (first.size() < 6) fail("RAR header truncated");
        const auto crc = static_cast<std::uint32_t>(le(first, 0, 4));
        std::size_t at = 4;
        const auto header_size = vint(first, at);
        if (header_size == 0 || header_size > max_rar5_header) fail("RAR5 header size out of bounds");
        const auto total = at + static_cast<std::size_t>(header_size);
        if (total > size - pos) fail("RAR header truncated");
        const auto header = read_exact(read, pos, total, first);
        if (header.empty()) { cat.complete = false; return cat; }
        if (crc32(std::string_view(header).substr(4)) != crc) fail("RAR5 header CRC mismatch");
        const auto type = vint(header, at);
        const auto hflags = vint(header, at);
        const auto extra_size = (hflags & 0x1) ? vint(header, at) : 0;
        const auto data_size = (hflags & 0x2) ? vint(header, at) : 0;
        if (extra_size > total || total - extra_size < at) fail("RAR5 extra area out of bounds");
        const auto extra_at = total - static_cast<std::size_t>(extra_size);
        if (type == 1) {
            const auto archive_flags = vint(header, at);
            cat.volume = archive_flags & 0x1;
            cat.solid_archive = archive_flags & 0x4;
        } else if (type == 4) {
            cat.encrypted_headers = true;
            return cat;
        } else if (type == 2 || type == 3) {
            const auto file_flags = vint(header, at);
            const auto unpacked = vint(header, at);
            vint(header, at);  // attributes
            if (file_flags & 0x2) at += 4;  // modification time
            Member m;
            if (file_flags & 0x4) { m.crc32 = static_cast<std::uint32_t>(le(header, at, 4)); m.has_crc = true; at += 4; }
            const auto compression = vint(header, at);
            vint(header, at);  // host OS
            const auto name_size = vint(header, at);
            if (name_size > extra_at || at > extra_at - name_size) fail("RAR5 file name out of bounds");
            const auto name = std::string_view(header).substr(at, static_cast<std::size_t>(name_size));
            for (std::size_t record = extra_at; record < total;) {
                const auto record_size = vint(header, record);
                const auto body = record;
                if (record_size == 0 || record_size > total - body) fail("RAR5 extra record out of bounds");
                const auto record_type = vint(header, record);
                if (record_type == 1) m.encrypted = true;
                // File hash: type 0 is BLAKE2sp, 32 bytes.
                if (record_type == 2 && record < body + record_size && vint(header, record) == 0 &&
                    body + record_size - record >= 32) {
                    m.has_blake2 = true;
                    m.blake2_head = static_cast<std::uint32_t>(le(header, record, 4));
                }
                record = body + static_cast<std::size_t>(record_size);
            }
            if (type == 2) {
                if (cat.members.size() >= max_members) fail("Too many RAR members");
                m.name = slashes(std::string(name));
                m.name_encoding = valid_utf8(name) ? "utf-8" : "oem";
                m.header_offset = pos;
                m.header_size = total;
                m.data_offset = pos + total;
                m.packed = data_size;
                m.size = (file_flags & 0x8) ? 0 : unpacked;
                m.unpack_version = static_cast<unsigned>(compression & 0x3f);
                m.method = static_cast<unsigned>((compression >> 7) & 0x7);
                m.stored = m.method == 0;
                m.solid = compression & 0x40;
                m.directory = file_flags & 0x1;
                m.split = hflags & (0x8 | 0x10);
                if (!m.directory) {
                    // RAR 5.0 gives four bits of doublings; RAR 7.0 five, and thirty-seconds on top.
                    m.dictionary = std::uint64_t{units::kibi{128}} << ((compression >> 10) & (m.unpack_version == 0 ? 0x0f : 0x1f));
                    if (m.unpack_version == 1) m.dictionary += m.dictionary / 32 * ((compression >> 15) & 0x1f);
                }
                check_member_bounds(m, size);
                cat.members.push_back(std::move(m));
            }
        } else if (type == 5) {
            break;
        }
        if (data_size > size - pos - total) fail("RAR5 block data exceeds archive");
        pos += total + data_size;
    }
    return cat;
}
}  // namespace detail

// nullopt: not a RAR archive. Throws std::runtime_error on structural damage.
inline std::optional<Catalog> walk(const Read& read, std::uint64_t size, std::size_t max_members = 32768) {
    if (size < 8) return std::nullopt;
    const auto signature = read(0, 8);
    if (signature.size() >= 8 && std::string_view(signature).substr(0, 8) == std::string_view("Rar!\x1a\x07\x01\x00", 8))
        return detail::walk5(read, size, max_members);
    if (signature.size() >= 7 && std::string_view(signature).substr(0, 7) == std::string_view("Rar!\x1a\x07\x00", 7))
        return detail::walk4(read, size, max_members);
    return std::nullopt;
}

}  // namespace doujin::rar
