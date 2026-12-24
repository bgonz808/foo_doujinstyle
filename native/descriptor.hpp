#pragma once
#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace doujin {
struct ZipLocator {
    std::string raw_name;
    std::uint64_t local_header;
    std::uint32_t crc;
    bool operator==(const ZipLocator&) const = default;
};

// Where a ZIP member's header sits, and the member's checksum: a hint for reading the header and the first audio
// in one request. A header that does not match leaves the member to be found by name.
struct MemberAt {
    std::uint64_t local_header;
    std::uint32_t crc;
    bool operator==(const MemberAt&) const = default;
};

// Stored member of a container without a central directory (RAR): the published
// reference carries the exact data location; playback never re-walks headers.
struct MemberData {
    std::uint64_t offset;
    std::uint32_t packed_size, size, crc;
    bool operator==(const MemberData&) const = default;
};

// How a container member's bytes are packed: an UnRAR algorithm (rar_unpack.hpp, unpack_method) and the
// look-back it needs. Absent for a stored member.
struct MemberCoding {
    unsigned method;
    std::uint64_t dictionary;
    bool operator==(const MemberCoding&) const = default;
};
// In ZipMember::method: a RAR-compressed member, with the UnRAR algorithm in the bits below.
inline constexpr std::uint16_t rar_coded = 0x8000;

// CUE track range in CD frames (1/75 s) from the start of the member; open end = member end.
struct TrackFrames {
    std::uint64_t start;
    std::optional<std::uint64_t> end;
    bool operator==(const TrackFrames&) const = default;
};

struct Descriptor {
    std::string url;
    std::string referrer;
    std::string member;
    std::optional<ZipLocator> zip_locator;
    std::optional<MemberAt> member_at;
    // empty = ZIP (located by name or ZIP locator); "rar" requires member_data; "file" = the download is the member
    std::string container;
    std::optional<MemberCoding> member_coding;  // a compressed "rar" member
    std::optional<MemberData> member_data;
    std::string member_key;  // what the host needs to read this file besides its address (a MEGA folder file's key)
    std::optional<TrackFrames> track_frames;
    std::string filename;
    std::string release_id;
    std::map<std::string, std::string> metadata;
    std::map<std::string, std::vector<std::string>> multi_metadata;
    std::map<std::string, std::uint64_t> technical;
    std::map<std::string, std::string> technical_text;
    std::array<std::string, 4> catalog_sources;
    bool has_catalog_sources = false;
};

struct ContentRange {
    std::uint64_t first, last, size;
};

struct MegaLink {
    std::string handle;
    std::array<unsigned char, 32> key;
    std::string folder;  // the folder the file is asked for through; empty for a public file of its own
};
MegaLink parse_mega_link(std::string_view url);
// Whether an address is MEGA's own for one file inside a folder: "https://mega.nz/folder/<folder>#<key>/file/<file>".
bool mega_folder_file_address(std::string_view url);
// A MEGA file by its address and, for a file inside a folder, the file's own key (43 characters, from the folder's
// listing; the address does not hold it). A public file's link holds its key: `key` is then empty.
MegaLink mega_file(std::string_view url, std::string_view key);
ContentRange mega_range(std::string_view header, std::uint64_t size);
void validate_archive_url(std::string_view url);
std::string format_release_date(std::string_view value);
std::string release_event_from_tag(std::string_view value);
std::string catalog_number_from_tag(std::string_view value);
constexpr std::array catalog_number_tags{"CATALOGNUMBER", "CATALOG NUMBER", "CATALOGID"};
constexpr std::array catalog_source_names{"Track", "Release", "Lookup", "Album"};
std::vector<std::size_t> catalog_source_order(std::string_view order);

struct ZipMember {
    std::uint64_t offset;
    std::uint32_t packed_size, size, crc;
    std::uint16_t method;
};

using ZipReadAt = std::function<void(std::uint64_t, std::span<unsigned char>)>;
std::optional<ZipMember> find_zip_member(std::uint64_t size, std::string_view member, const ZipReadAt& read);
std::optional<ZipMember> find_zip_member(std::uint64_t size, const ZipLocator& locator, const ZipReadAt& read);
// The member a locator names, from its own header alone (no directory read); nothing when the header cannot decide.
std::optional<ZipMember> zip_member_at_header(std::uint64_t size, const ZipLocator& locator, const ZipReadAt& read);
ZipLocator parse_zip_locator(std::string_view text);
std::string format_zip_locator(const ZipLocator& locator);
MemberAt parse_member_at(std::string_view text);
std::string format_member_at(const MemberAt& at);
MemberData parse_member_data(std::string_view text);
std::string format_member_data(const MemberData& data);
MemberCoding parse_member_coding(std::string_view text);  // "rar29:4194304"
std::string format_member_coding(const MemberCoding& coding);
TrackFrames parse_track_frames(std::string_view text);
std::string format_track_frames(const TrackFrames& frames);
// Stored member addressed by published data location; nullopt when it falls outside the archive.
std::optional<ZipMember> member_from_data(const MemberData& data, std::uint64_t archive_size,
                                          const std::optional<MemberCoding>& coding = {});
// A RAR-compressed member's method holds its UnRAR algorithm and the look-back window to decode it with (the
// member's dictionary rounded up to a power of two).
inline bool rar_member(const ZipMember& member) { return (member.method & rar_coded) != 0; }
inline unsigned rar_algorithm(const ZipMember& member) { return member.method & 0x7fu; }
inline std::uint64_t rar_window(const ZipMember& member) { return std::uint64_t{1} << ((member.method >> 7) & 0x3fu); }
// A container member's place as one piece of text, for a path: its data, then ";" and its coding when compressed.
struct MemberPlace {
    MemberData data;
    std::optional<MemberCoding> coding;
    bool operator==(const MemberPlace&) const = default;
};
MemberPlace parse_member_place(std::string_view text);
std::string format_member_place(const MemberPlace& place);
// One resolution path for every container: published member data (RAR), else ZIP locator, else ZIP name.
std::optional<ZipMember> resolve_member(const Descriptor& descriptor, std::uint64_t size, const ZipReadAt& read);

enum class ArtworkType { front, back, disc, artist };
std::vector<std::string> find_zip_artwork(std::uint64_t size, std::string_view track, std::string_view album,
                                         ArtworkType type, std::uint32_t limit, const ZipReadAt& read);
struct SingleMemberZip {
    std::string header, trailer;
};
SingleMemberZip make_single_member_zip(const ZipMember& entry, std::string_view name);

Descriptor parse_descriptor(std::string_view text);
// A reference's place in its release: disc, then track; zero where a number is not given ("3/12" is track 3).
std::pair<unsigned, unsigned> disc_and_track(const Descriptor& reference);
// Playing order within a release: the file's folder in its archive, so that an archive of several albums keeps
// each together; then disc, track, and the file's own place, so that tracks without numbers keep the archive's order.
std::tuple<std::string, unsigned, unsigned, std::string> playing_place(const Descriptor& reference);
// Whether `a` plays before `b`, with names compared by `text` (negative, zero, positive): the player's own
// comparison of names, which reads the numbers in them.
template <class Text>
bool plays_before(const std::tuple<std::string, unsigned, unsigned, std::string>& a,
                  const std::tuple<std::string, unsigned, unsigned, std::string>& b, Text text) {
    if (const int folder = text(std::get<0>(a).c_str(), std::get<0>(b).c_str())) return folder < 0;
    if (std::get<1>(a) != std::get<1>(b)) return std::get<1>(a) < std::get<1>(b);
    if (std::get<2>(a) != std::get<2>(b)) return std::get<2>(a) < std::get<2>(b);
    return text(std::get<3>(a).c_str(), std::get<3>(b).c_str()) < 0;
}
std::string release_id_from_filename(std::string_view path);
std::string release_id_from_reference_path(std::string_view path);
std::string_view referrer_policy(std::string_view value);
std::string navigation_referrer(std::string_view source, std::string_view target, std::string_view policy = {});
std::string navigation_request_headers(std::string_view referring, std::string_view target);
ContentRange parse_content_range(std::string_view header);
void validate_url(std::string_view url);
std::string encode_hex(std::string_view text);
std::string decode_hex(std::string_view text, std::size_t max_bytes = 8192);
}
