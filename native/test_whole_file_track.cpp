// A download that is one audio file is published as a track whose member is the whole file.
#include "reference_projection.hpp"

#include <cassert>
#include <stdexcept>
#include <string>

namespace {
const nlohmann::ordered_json release = nlohmann::ordered_json::parse(
    R"({"id":16229,"url":"https://doujinstyle.com/?p=page&type=1&id=16229","title":"Single","album":"Single"})");
const nlohmann::ordered_json archive = nlohmann::ordered_json::parse(R"({
    "format":"file","archive_bytes":44850079,"audio_members":1,
    "inventory":[{"path":"01 Song.flac","suffix":".flac","kind":"audio_candidate","zip_method":0,"zip_header_offset":0,
                  "uncompressed_bytes":44850079,"compressed_bytes":44850079,"crc32":"00000000"}],
    "audio_probes":{"01 Song.flac":{"metadata":{"codec":"FLAC","sample_rate_hz":44100,"duration_seconds":300.0}}}})");
const nlohmann::ordered_json no_tracklists = nlohmann::ordered_json::array();

bool has_line(const std::string& text, const std::string& line) { return ("\n" + text).find("\n" + line + "\n") != std::string::npos; }
template <class Fn> void refused(Fn fn) {
    try { fn(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected a track file to be refused");
}
}  // namespace

int main() {
    const std::string share = "https://www.mediafire.com/file/abc/01_Song.flac/file";
    const doujin::projection::ReleaseProjection projection(release, archive, no_tracklists);
    const auto text = projection.descriptor(archive.at("inventory").at(0), share);
    // The link is the file's; the member is the whole of it, from its first byte.
    assert(has_line(text, "URL=" + share) && has_line(text, "MEMBER=01 Song.flac"));
    assert(has_line(text, "ARCHIVE_CONTAINER=file") && has_line(text, "MEMBER_DATA=0:44850079:44850079:0"));
    assert(text.find("MEMBER_CODING") == std::string::npos && text.find("MEMBER_LOCATOR") == std::string::npos);

    // It reads back as a track of that member.
    const auto track = doujin::parse_descriptor(text);
    assert(track.container == "file" && track.member == "01 Song.flac" && track.url == share);
    assert(track.member_data && track.member_data->offset == 0 && track.member_data->size == 44850079 &&
           track.member_data->packed_size == 44850079);
    const auto member = doujin::member_from_data(*track.member_data, 44850079, track.member_coding);
    assert(member && member->offset == 0 && member->size == 44850079 && member->method == 0);

    // A host folder's file is such a track at its own address, with what the host needs to read it beside it.
    const std::string address = "https://mega.nz/folder/FolderID#" + std::string(22, 'A') + "/file/fileAAAA";
    const auto folder = nlohmann::ordered_json::parse(R"({"format":"folder","audio_members":1,
        "inventory":[{"path":"Disc 2/01 Second.flac","suffix":".flac","kind":"audio_candidate","zip_method":0,"zip_header_offset":0,
                      "uncompressed_bytes":2000,"compressed_bytes":2000,"crc32":"00000000"}]})");
    auto item = folder.at("inventory").at(0);
    item["address"] = address;
    item["key"] = std::string(43, 'A');
    const doujin::projection::ReleaseProjection listed(release, folder, no_tracklists);
    const auto file_text = listed.descriptor(item, "https://mega.nz/folder/FolderID#" + std::string(22, 'A'));
    assert(has_line(file_text, "URL=" + address) && has_line(file_text, "MEMBER=Disc 2/01 Second.flac"));
    assert(has_line(file_text, "ARCHIVE_CONTAINER=file") && has_line(file_text, "MEMBER_DATA=0:2000:2000:0"));
    assert(has_line(file_text, "MEMBER_KEY=" + std::string(43, 'A')) && has_line(file_text, "FILENAME=01 Second.flac"));
    const auto file_track = doujin::parse_descriptor(file_text);
    assert(file_track.url == address && file_track.member_key == std::string(43, 'A') && file_track.container == "file");
    // The key belongs to a whole file, and is letters, digits, '-' and '_' only.
    const std::string keyed = "DOUJIN-TRACK 1\nURL=" + address + "\nMEMBER=a.flac\nARCHIVE_CONTAINER=file\nMEMBER_DATA=0:9:9:0\n";
    (void)doujin::parse_descriptor(keyed + "MEMBER_KEY=" + std::string(43, 'B') + "\n");
    refused([&] { (void)doujin::parse_descriptor(keyed + "MEMBER_KEY=has space\n"); });
    refused([&] { (void)doujin::parse_descriptor(keyed + "MEMBER_KEY=" + std::string(200, 'B') + "\n"); });
    refused([&] { (void)doujin::parse_descriptor(keyed); });  // a folder's file without its key cannot be read
    refused([&] { (void)doujin::parse_descriptor("DOUJIN-TRACK 1\nURL=https://download.example/a.rar\nMEMBER=a.flac\n"
                                                 "ARCHIVE_CONTAINER=rar\nMEMBER_DATA=1:9:9:4\nMEMBER_KEY=" + std::string(43, 'B') + "\n"); });

    // A whole file starts at its first byte and is not packed.
    const std::string head = "DOUJIN-TRACK 1\nURL=" + share + "\nMEMBER=01 Song.flac\nARCHIVE_CONTAINER=file\n";
    (void)doujin::parse_descriptor(head + "MEMBER_DATA=0:100:100:0\n");
    refused([&] { (void)doujin::parse_descriptor(head + "MEMBER_DATA=5:100:100:0\n"); });
    refused([&] { (void)doujin::parse_descriptor(head + "MEMBER_DATA=0:90:100:0\nMEMBER_CODING=rar29:4194304\n"); });
    refused([&] { (void)doujin::parse_descriptor(head); });
    refused([&] { (void)doujin::parse_descriptor(head + "MEMBER_DATA=0:100:100:0\nCUE_FRAMES=0:100\nARCHIVE_CONTAINER=7z\n"); });
}
