// RAR4/RAR5 header walk contract: headers only, never decompression.
#include "rar_catalog.hpp"
#include <cassert>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string>

using doujin::rar::crc32;
using doujin::rar::Version;
using doujin::rar::walk;

namespace {
std::string le(std::uint64_t value, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; ++i) out += static_cast<char>((value >> (8 * i)) & 0xff);
    return out;
}
std::string vint(std::uint64_t value) {
    std::string out;
    do {
        auto byte = static_cast<unsigned char>(value & 0x7f);
        value >>= 7;
        if (value) byte |= 0x80;
        out += static_cast<char>(byte);
    } while (value);
    return out;
}

// RAR4: CRC16 = low half of CRC32 over everything after the CRC field.
std::string rar4_block(unsigned type, unsigned flags, const std::string& body) {
    const std::string tail = std::string(1, static_cast<char>(type)) + le(flags, 2) + le(7 + body.size(), 2) + body;
    return le(crc32(tail) & 0xffff, 2) + tail;
}
std::string rar4_file(const std::string& name, unsigned flags, unsigned method, const std::string& data,
                      std::uint64_t unpacked) {
    const std::string body = le(data.size(), 4) + le(unpacked, 4) + std::string(1, '\x02') + le(crc32(data), 4) +
        le(0, 4) + std::string(1, '\x1d') + std::string(1, static_cast<char>(method)) + le(name.size(), 2) +
        le(0x20, 4) + name;
    return rar4_block(0x74, flags | 0x8000, body) + data;
}
const std::string rar4_marker("Rar!\x1a\x07\x00", 7);

// RAR5: CRC32 over the header-size vint and the header it sizes.
std::string rar5_block(std::uint64_t type, std::uint64_t flags, const std::string& fields,
                       const std::string& extra = {}, const std::string& data = {}) {
    std::string header = vint(type) + vint(flags | (extra.empty() ? 0 : 1) | (data.empty() ? 0 : 2));
    if (!extra.empty()) header += vint(extra.size());
    if (!data.empty()) header += vint(data.size());
    header += fields + extra;
    const std::string sized = vint(header.size()) + header;
    return le(crc32(sized), 4) + sized + data;
}
std::string rar5_file(const std::string& name, std::uint64_t file_flags, unsigned method, bool solid,
                      const std::string& data, const std::string& extra = {}) {
    const std::uint64_t compression = (std::uint64_t(method) << 7) | (solid ? 0x40 : 0) | (2u << 10);
    std::string fields = vint(file_flags | 0x4) + vint(data.size()) + vint(0x20) + le(crc32(data), 4) +
        vint(compression) + vint(0) + vint(name.size()) + name;
    return rar5_block(2, 0, fields, extra, data);
}
// A RAR5 file with no CRC32; `hash` is its BLAKE2sp record's 32 bytes, or empty for no checksum at all.
std::string rar5_uncrced(const std::string& name, unsigned method, const std::string& data, const std::string& hash) {
    const std::uint64_t compression = (std::uint64_t(method) << 7) | (2u << 10);
    const std::string fields = vint(0) + vint(data.size()) + vint(0x20) + vint(compression) + vint(0) + vint(name.size()) + name;
    const std::string body = vint(2) + vint(0) + hash;
    return rar5_block(2, 0, fields, hash.empty() ? std::string() : vint(body.size()) + body, data);
}
const std::string rar5_marker("Rar!\x1a\x07\x01\x00", 8);

doujin::rar::Read reader(const std::string& archive, unsigned* calls = nullptr) {
    return [&archive, calls](std::uint64_t offset, std::size_t length) {
        if (calls) ++*calls;
        return offset >= archive.size() ? std::string() : archive.substr(static_cast<std::size_t>(offset), length);
    };
}

template <typename F> bool throws(F&& f) {
    try { f(); } catch (const std::runtime_error&) { return true; }
    return false;
}
}

int main() {
    assert(crc32("123456789") == 0xCBF43926u);

    // RAR4: stored audio, compressed CUE, encoded-Unicode name, flags, directory, end.
    // High byte 0xFF; ops: 'a' (low byte), U+FF0F (high byte + 0x0F), 'b', then copy 2+2 OEM chars ".jpg".
    const std::string encoded_name = std::string("a?b.jpg") + '\0' + std::string("\xff\x13\x61\x0f\x62\x02", 6);
    std::string rar4 = rar4_marker + rar4_block(0x73, 0, std::string(6, '\0'));
    rar4 += rar4_file("Album\\Disc-1.flac", 0x0000, 0x30, "FLACDATA", 8);
    rar4 += rar4_file("Album\\Disc-1.cue", 0x0000, 0x33, "packed-cue", 1939);
    rar4 += rar4_file(encoded_name, 0x0200, 0x30, "JPG", 3);
    rar4 += rar4_file("utf8\xef\xbc\x8fname.log", 0x0200, 0x30, "L", 1);
    rar4 += rar4_file("solid.flac", 0x0010, 0x33, "S", 9);
    rar4 += rar4_file("locked.flac", 0x0004, 0x30, "E", 1);
    rar4 += rar4_file("split.flac", 0x0002, 0x30, "P", 1);
    rar4 += rar4_file("Album", 0x00e0, 0x30, "", 0);
    rar4 += rar4_block(0x7b, 0x4000, "");
    unsigned calls = 0;
    const auto cat4 = walk(reader(rar4, &calls), rar4.size());
    assert(cat4 && cat4->version == Version::rar4 && !cat4->solid_archive && !cat4->encrypted_headers);
    assert(cat4->members.size() == 8);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    const auto& flac = cat4->members[0];  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(flac.name == "Album/Disc-1.flac" && flac.stored && flac.method == 0x30 && flac.unpack_version == 29);
    assert(rar4.substr(static_cast<std::size_t>(flac.data_offset), flac.packed) == "FLACDATA");
    assert(flac.has_crc && flac.crc32 == crc32("FLACDATA") && flac.size == 8);
    const auto& cue = cat4->members[1];  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cue.name == "Album/Disc-1.cue" && !cue.stored && cue.method == 0x33 && cue.size == 1939 && cue.packed == 10);
    assert(rar4.substr(static_cast<std::size_t>(cue.header_offset), cue.header_size).size() == cue.header_size);
    // Read on its own: stored or compressed, but not continuing another's dictionary, locked, split or a folder.
    assert(doujin::rar::alone(*cat4, flac) && doujin::rar::alone(*cat4, cue));  // NOLINT(bugprone-unchecked-optional-access): asserted above
    for (const std::size_t other : {4u, 5u, 6u, 7u}) assert(!doujin::rar::alone(*cat4, cat4->members[other]));  // NOLINT(bugprone-unchecked-optional-access): asserted above
    // What the unpacker must hold to read a member: RAR4 says it in three bits of the flags.
    assert(cue.dictionary == 65536u);
    assert(cat4->members[4].dictionary == 65536u && cat4->members[7].directory && cat4->members[7].dictionary == 0);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat4->members[2].name == "a\xef\xbc\x8f" "b.jpg");  // NOLINT(bugprone-unchecked-optional-access): asserted above; encoded Unicode: U+FF0F
    assert(cat4->members[3].name == "utf8\xef\xbc\x8fname.log");  // NOLINT(bugprone-unchecked-optional-access): asserted above; Unicode flag, no NUL: UTF-8
    assert(cat4->members[4].solid && !cat4->members[4].encrypted);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat4->members[5].encrypted && cat4->members[6].split);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat4->members[7].directory);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(calls <= 2 * cat4->members.size() + 4);  // NOLINT(bugprone-unchecked-optional-access): asserted above

    assert(cat4->complete);  // NOLINT(bugprone-unchecked-optional-access): asserted above

    // Budget-limited reader: bytes past a window are unavailable (short read inside the
    // declared size). The walk returns what it saw, marked incomplete, instead of failing.
    const std::size_t window = rar4_marker.size() + 13 + 49 + 8 + 10;  // through the CUE header's start
    const auto limited = [&rar4, window](std::uint64_t offset, std::size_t length) {
        if (offset >= window) return std::string();
        return rar4.substr(static_cast<std::size_t>(offset),
                           std::min<std::size_t>(length, window - static_cast<std::size_t>(offset)));
    };
    const auto partial = walk(limited, rar4.size());
    assert(partial && !partial->complete && partial->members.size() == 1);
    assert(partial->members[0].name == "Album/Disc-1.flac");  // NOLINT(bugprone-unchecked-optional-access): asserted above

    // RAR4 header encryption: nothing beyond the main header is readable.
    const std::string locked4 = rar4_marker + rar4_block(0x73, 0x0080 | 0x0008, std::string(6, '\0'));
    const auto hidden4 = walk(reader(locked4), locked4.size());
    assert(hidden4 && hidden4->encrypted_headers && hidden4->solid_archive && hidden4->members.empty());

    // Corrupt header CRC and truncation fail closed.
    std::string corrupt = rar4;
    corrupt[rar4_marker.size() + 13 + 20] ^= 0x01;  // inside the first file header
    assert(throws([&] { walk(reader(corrupt), corrupt.size()); }));
    const std::string cut = rar4.substr(0, rar4_marker.size() + 13 + 20);
    assert(throws([&] { walk(reader(cut), cut.size()); }));

    // RAR5: stored with CRC, compressed, solid, encrypted extra record, directory, end.
    const std::string crypt_record_body = vint(1) + vint(0) + vint(0) + std::string(1, '\x0f') + std::string(32, '\x11');
    const std::string crypt_extra = vint(crypt_record_body.size()) + crypt_record_body;
    std::string rar5 = rar5_marker + rar5_block(1, 0, vint(0x4));  // solid archive flag
    rar5 += rar5_file("Disc 1/track.flac", 0, 0, false, "FLAC5");
    rar5 += rar5_file("Disc 1/disc.cue", 0, 3, false, "packed");
    rar5 += rar5_file("Disc 1/next.flac", 0, 3, true, "SOLID");
    rar5 += rar5_file("secret.flac", 0, 0, false, "X", crypt_extra);
    rar5 += rar5_file("Disc 1", 0x1, 0, false, "");
    rar5 += rar5_block(5, 0, vint(0));
    const auto cat5 = walk(reader(rar5), rar5.size());
    assert(cat5 && cat5->version == Version::rar5 && cat5->solid_archive && cat5->members.size() == 5);
    const auto& track = cat5->members[0];  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(track.name == "Disc 1/track.flac" && track.stored && track.method == 0 && track.has_crc);
    assert(rar5.substr(static_cast<std::size_t>(track.data_offset), track.packed) == "FLAC5");
    assert(!cat5->members[1].stored && cat5->members[1].method == 3 && !cat5->members[1].solid);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat5->members[2].solid);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    // In an archive marked solid, only a stored member is read on its own.
    assert(doujin::rar::alone(*cat5, track) && !doujin::rar::alone(*cat5, cat5->members[1]));  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat5->members[1].dictionary == 524288u);  // RAR5: 128 KiB doubled twice  NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat5->members[3].encrypted);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(cat5->members[4].directory);  // NOLINT(bugprone-unchecked-optional-access): asserted above

    // RAR5 made with BLAKE2 checksums: no CRC32. A stored file is still read on its own, told apart by its hash;
    // a compressed one is not, since what it decodes to could not be checked; nor is a file with no checksum.
    std::string hash(32, '\0');
    for (std::size_t i = 0; i < hash.size(); ++i) hash[i] = static_cast<char>(0xa0 + i);
    std::string hashed = rar5_marker + rar5_block(1, 0, vint(0));
    hashed += rar5_uncrced("a/stored.flac", 0, "FLACDATA", hash);
    hashed += rar5_uncrced("a/packed.flac", 3, "packed", hash);
    hashed += rar5_uncrced("a/bare.flac", 0, "FLAC", {});
    hashed += rar5_block(5, 0, vint(0));
    const auto blake = walk(reader(hashed), hashed.size());
    assert(blake && blake->members.size() == 3);
    const auto& kept = blake->members[0];  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(!kept.has_crc && kept.has_blake2 && kept.blake2_head == 0xa3a2a1a0u && kept.stored);
    assert(doujin::rar::alone(*blake, kept));
    assert(blake->members[1].has_blake2 && !doujin::rar::alone(*blake, blake->members[1]));  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(!blake->members[2].has_blake2 && !doujin::rar::alone(*blake, blake->members[2]));  // NOLINT(bugprone-unchecked-optional-access): asserted above
    // A file with a CRC32 is told apart by it, hash or no hash.
    assert(!track.has_blake2 && doujin::rar::identity(track) == track.crc32 && doujin::rar::identity(kept) == 0xa3a2a1a0u);

    // RAR5 archive encryption header hides all file headers.
    const std::string locked5 = rar5_marker + rar5_block(4, 0, vint(0) + vint(0) + std::string(1, '\x0f') + std::string(16, '\x22'));
    const auto hidden5 = walk(reader(locked5), locked5.size());
    assert(hidden5 && hidden5->encrypted_headers && hidden5->members.empty());
    std::string corrupt5 = rar5;
    corrupt5[rar5_marker.size() + 2] ^= 0x01;
    assert(throws([&] { walk(reader(corrupt5), corrupt5.size()); }));

    // Not RAR: no catalog, no exception.
    const std::string zip("PK\x03\x04", 4);
    assert(!walk(reader(zip), zip.size()));

    std::cout << "rar catalog tests passed\n";
    return 0;
}
