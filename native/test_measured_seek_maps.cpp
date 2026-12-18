// Seek maps measured during playback live in the catalog (the source of truth), and every .djt
// written from it carries what they resolve: a CUE track's own bitrate instead of the disc
// average. Owner direction (2026-12-04): playback heals the reference; regeneration reaches the
// same conclusion; measurements hold only while the member is the one measured.
#include "measured_seek_maps.hpp"
#include "reference_projection.hpp"
#include <cassert>
#include <string>
#include <vector>

namespace {
using doujin::flac::Metadata;
using doujin::flac::SeekPoint;

sqlite3* open_memory() {
    sqlite3* db = nullptr;
    assert(sqlite3_open(":memory:", &db) == SQLITE_OK);
    return db;
}

bool has_table(sqlite3* db) {
    auto row = doujin::prepare(db, "SELECT 1 FROM sqlite_master WHERE type='table' AND name='measured_seek_maps'");
    return doujin::next(row.get());
}

// A 30 s, 44.1 kHz CUE image (4096-sample frames) whose three tracks are 500, 1200 and 800 kbps
// by their byte spans; the image's audio averages 836 kbps (3,133,192 bytes after its 42-byte
// header, over 30 s), though the probe's whole-file figure says 900.
constexpr std::uint64_t audio_offset = 8234, total_samples = 1323000;
constexpr std::uint64_t member_size = audio_offset + 2125000 + 1000000;
constexpr std::uint32_t member_crc = 0x1234abcd;

Metadata image() {
    Metadata m;
    m.sample_rate = 44100;
    m.total_samples = total_samples;
    m.audio_offset = audio_offset;
    m.padding = doujin::flac::Padding{42, 8192, true};
    return m;
}

const SeekPoint start1{0, 0, 4096}, start2{std::uint64_t{107} * 4096, 625000, 4096}, start3{std::uint64_t{215} * 4096, 2125000, 4096};

std::vector<std::uint8_t> map_of(std::vector<SeekPoint> points, Metadata m = image()) {
    return doujin::flac::encode_seek_map(m, points);
}

const nlohmann::ordered_json release = nlohmann::ordered_json::parse(R"({"id":5,"url":"https://doujinstyle.com/?p=page&type=1&id=5",
    "title":"Album","album":"Album"})");
const nlohmann::ordered_json archive = nlohmann::ordered_json::parse(R"({"format":"zip",
    "inventory":[{"path":"a/disc.cue","suffix":".cue","kind":"metadata"},
                 {"path":"a/Disc.flac","suffix":".flac","kind":"audio_candidate","zip_method":0,
                  "uncompressed_bytes":3133234,"compressed_bytes":3133234,"crc32":"1234abcd","zip_header_offset":0}],
    "audio_probes":{"a/Disc.flac":{"metadata":{"sample_rate_hz":44100,"channels":2,"bits_per_sample":16,
                  "codec":"FLAC","duration_seconds":30.0,"file_average_bitrate_bps":900000}}},
    "cue_sheets":{"a/disc.cue":{"status":"parsed","files":[{"member":"a/Disc.flac","tracks":[
        {"number":1,"start":0,"end":750},{"number":2,"start":750,"end":1500},{"number":3,"start":1500}]}]}}})");
constexpr std::string_view share = "https://www.mediafire.com/file/abc/Album (Disc).zip/file";

const nlohmann::ordered_json no_tracklists = nlohmann::ordered_json::array();

std::string field(const std::string& text, const std::string& key) {
    const auto at = text.find("\n" + key + "=");
    if (at == std::string::npos) return "";
    const auto start = at + key.size() + 2;
    return text.substr(start, text.find('\n', start) - start);
}

// Each CUE track's field `key` as projected with `members` measured.
std::vector<std::string> projected(const doujin::measured::Members& members, const std::string& key) {
    // The projection holds its inputs by reference: all of them outlive it here.
    doujin::projection::ReleaseProjection projection(release, archive, no_tracklists);
    projection.measured(members);
    const auto& item = archive.at("inventory").at(1);
    std::vector<std::string> out;
    for (const auto& track : projection.cue_tracks("a/Disc.flac")) {
        const auto text = projection.descriptor(item, share, &track);
        assert(text.find("\nURL=" + doujin::projection::reference_url(share) + "\n") != std::string::npos);
        out.push_back(field(text, key));
    }
    return out;
}

std::vector<std::string> bitrates(const doujin::measured::Members& members) { return projected(members, "BITRATE_KBPS"); }

// Owner request (2026-12-04): whether a CUE track's bitrate is its own ("track") or the disc
// image's average ("disc"), so healing can be seen; PROPOSAL name and values.
std::vector<std::string> sources(const doujin::measured::Members& members) { return projected(members, "BITRATE_SOURCE"); }
}  // namespace

int main() {
    using namespace doujin::measured;
    const auto url = doujin::projection::reference_url(share);
    const std::string member = "a/Disc.flac";
    auto* db = open_memory();

    // A ZIP member found by name is published with its header position and checksum; one found by a locator
    // (a name that is not its raw bytes) already carries them there.
    for (const auto& at : projected({}, "MEMBER_AT")) assert(at == "0:305441741");
    {
        auto renamed = archive;
        renamed["inventory"][1]["zip_name"] = {{"raw", "815c"}};
        doujin::projection::ReleaseProjection projection(release, renamed, no_tracklists);
        const auto text = projection.descriptor(renamed.at("inventory").at(1), share, nullptr);
        assert(!field(text, "MEMBER_LOCATOR").empty() && field(text, "MEMBER_AT").empty());
    }

    // Reading never creates the table; nothing measured yet.
    assert(for_url(db, url).empty() && !has_table(db));

    // First measurement, then the same again (no change), then more points (merged).
    assert(record(db, url, member, member_crc, member_size, method_version, map_of({start1, start2}), 10));
    assert(!record(db, url, member, member_crc, member_size, method_version, map_of({start1, start2}), 11));
    assert(record(db, url, member, member_crc, member_size, method_version, map_of({start2, start3}), 12));
    auto found = for_url(db, url);
    assert(found.size() == 1 && found.at(member).crc == member_crc && found.at(member).size == member_size &&
           found.at(member).method == method_version &&
           found.at(member).map.points == std::vector<SeekPoint>({start1, start2, start3}));
    assert(for_url(db, url + "x").empty());

    // An older method never overwrites; malformed maps are refused.
    assert(!record(db, url, member, member_crc, member_size, method_version - 1, map_of({start1}), 13));
    bool refused = false;
    try { record(db, url, member, member_crc, member_size, method_version, std::vector<std::uint8_t>(7, 0), 14); }
    catch (const std::runtime_error&) { refused = true; }
    assert(refused && for_url(db, url).at(member).map.points.size() == 3);

    // The projection: each CUE track's own bitrate once both of its ends are measured.
    assert(bitrates({}) == std::vector<std::string>({"836", "836", "836"}));
    const auto all = for_url(db, url);
    assert(bitrates(all) == std::vector<std::string>({"500", "1200", "800"}));
    auto partial = all;
    partial.at(member).map.points = {start1, start2};
    assert(bitrates(partial) == std::vector<std::string>({"500", "836", "836"}));
    assert(sources({}) == std::vector<std::string>({"disc", "disc", "disc"}));
    assert(sources(all) == std::vector<std::string>({"track", "track", "track"}));
    assert(sources(partial) == std::vector<std::string>({"track", "disc", "disc"}));
    // Only while the member is the one measured (CRC, size) and the stream agrees.
    auto changed = all;
    changed.at(member).crc ^= 1;
    assert(bitrates(changed) == std::vector<std::string>({"836", "836", "836"}));
    changed = all;
    changed.at(member).size += 1;
    assert(bitrates(changed) == std::vector<std::string>({"836", "836", "836"}));
    changed = all;
    changed.at(member).map.meta.sample_rate = 48000;
    assert(bitrates(changed) == std::vector<std::string>({"836", "836", "836"}));

    // The member changed at the host: a new identity replaces the old measurement outright.
    assert(record(db, url, member, member_crc + 1, member_size, method_version, map_of({start1}), 15));
    found = for_url(db, url);
    assert(found.at(member).crc == member_crc + 1 && found.at(member).map.points == std::vector<SeekPoint>({start1}));
    sqlite3_close(db);
}
