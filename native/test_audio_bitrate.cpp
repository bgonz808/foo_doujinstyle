// Averages count audio, not tags and cover art (owner direction 2026-12-04: a bitrate must say
// what it counts, and a measured track's frames and the disc's average must count the same
// thing). The catalog's probes already know the large metadata: FLAC's fixed header, seek table
// and pictures; MP3's ID3v2 tag (cover art included); PCM WAV's exact rate. Anything else keeps
// the whole member's average.
#include "reference_projection.hpp"
#include <cassert>
#include <string>

namespace {
std::string field(const std::string& text, const std::string& key) {
    const auto at = text.find("\n" + key + "=");
    if (at == std::string::npos) return "";
    const auto start = at + key.size() + 2;
    return text.substr(start, text.find('\n', start) - start);
}

const nlohmann::ordered_json release = nlohmann::ordered_json::parse(R"({"id":7,"url":"https://doujinstyle.com/?p=page&type=1&id=7",
    "title":"Album","album":"Album"})");
// FLAC: 42-byte header, a 10-entry seek table, a 2,000,000-byte picture, 10,000,000 audio bytes
// over 100 s (800 kbps of audio; 960 kbps counting the whole file). MP3: a 1,000,000-byte ID3v2
// tag before 4,000,000 audio bytes over 200 s (160 kbps; 200 whole). PCM WAV at 1411.2 kbps with
// 1,000,000 bytes of other chunks (1491 whole). Opus: no metadata sizes known, whole average.
const nlohmann::ordered_json archive = nlohmann::ordered_json::parse(R"({"format":"zip",
    "inventory":[
      {"path":"a/01.flac","suffix":".flac","kind":"audio_candidate","uncompressed_bytes":12000230},
      {"path":"a/02.mp3","suffix":".mp3","kind":"audio_candidate","uncompressed_bytes":5000000},
      {"path":"a/03.wav","suffix":".wav","kind":"audio_candidate","uncompressed_bytes":18640044},
      {"path":"a/04.opus","suffix":".opus","kind":"audio_candidate","uncompressed_bytes":2500000}],
    "audio_probes":{
      "a/01.flac":{"metadata":{"codec":"FLAC","sample_rate_hz":44100,"duration_seconds":100.0,
                                "file_average_bitrate_bps":960018},
                   "artwork":[{"source":"FLAC PICTURE","block_bytes":2000000}],"seek_table_entries":10},
      "a/02.mp3":{"id3v2_bytes":1000000,"metadata":{"codec":"MP3","sample_rate_hz":44100,"duration_seconds":200.0,
                                "file_average_bitrate_bps":200000}},
      "a/03.wav":{"metadata":{"codec":"PCM","sample_rate_hz":44100,"duration_seconds":100.0,
                                "nominal_bitrate_bps":1411200,"file_average_bitrate_bps":1491204}},
      "a/04.opus":{"metadata":{"codec":"Opus","sample_rate_hz":48000,"duration_seconds":100.0,
                                "file_average_bitrate_bps":200000}}}})");
const nlohmann::ordered_json no_tracklists = nlohmann::ordered_json::array();
}  // namespace

int main() {
    // The projection holds its inputs by reference: all of them outlive it here.
    const doujin::projection::ReleaseProjection projection(release, archive, no_tracklists);
    const auto& items = archive.at("inventory");
    const auto bitrate = [&](std::size_t index) {
        return field(projection.descriptor(items.at(index), "https://www.mediafire.com/file/abc/a.zip/file"),
                     "BITRATE_KBPS");
    };
    assert(bitrate(0) == "800");   // picture, seek table and header excluded
    assert(bitrate(1) == "160");   // ID3v2 tag (and its cover) excluded
    assert(bitrate(2) == "1411");  // PCM: the exact rate, whatever other chunks the file carries
    assert(bitrate(3) == "200");   // nothing known about its metadata: the whole member
}
