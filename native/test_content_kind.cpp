// Content-first routing: magic decides, extensions only break ties or fill gaps.
#include "content_kind.hpp"
#include "audio_prefix.hpp"
#include <cassert>
#include <iostream>
#include <string>

using doujin::content::Evidence;
using doujin::content::Kind;
using doujin::content::sniff;

namespace {
// MPEG-1 Layer III, 128 kbit/s, 44.1 kHz, no CRC, no padding: 417-byte frames.
std::string mpeg_frames(int count) {
    std::string frame(417, '\0');
    frame[0] = '\xff'; frame[1] = '\xfb'; frame[2] = '\x90'; frame[3] = '\x00';
    std::string out;
    for (int i = 0; i < count; ++i) out += frame;
    return out;
}
std::string id3v2(std::size_t body) {
    std::string tag = std::string("ID3\x03\x00\x00", 6);
    tag += static_cast<char>((body >> 21) & 0x7f);
    tag += static_cast<char>((body >> 14) & 0x7f);
    tag += static_cast<char>((body >> 7) & 0x7f);
    tag += static_cast<char>(body & 0x7f);
    return tag + std::string(body, '\0');
}
}

int main() {
    // Strong magic beats a lying extension, and the conflict is reported.
    auto flac = sniff(std::string("fLaC\0\0\0\x22", 8), "Disc 1.mp3");
    assert(flac.kind == Kind::flac && flac.evidence == Evidence::magic);
    assert(flac.extension_kind == Kind::mp3 && flac.extension_conflict());

    // MP3 is recognised by content, not by name: ID3v2 + valid frames under a .flac name.
    auto tagged = sniff(id3v2(10) + mpeg_frames(2), "track.flac");
    assert(tagged.kind == Kind::mp3 && tagged.evidence == Evidence::magic && tagged.extension_conflict());
    auto raw = sniff(mpeg_frames(2), "track.bin");
    assert(raw.kind == Kind::mp3 && raw.evidence == Evidence::magic && !raw.extension_conflict());
    auto single = sniff(mpeg_frames(1).substr(0, 8), "track.mp3");
    assert(single.kind == Kind::mp3 && single.evidence == Evidence::weak_magic);
    auto oversized_tag = sniff(id3v2(4000).substr(0, 64), "x");  // frames beyond the probe
    assert(oversized_tag.kind == Kind::mp3 && oversized_tag.evidence == Evidence::weak_magic);

    // Inconclusive content falls back to the extension, never the reverse.
    auto hint = sniff(std::string(64, '\x01'), "song.MP3");
    assert(hint.kind == Kind::mp3 && hint.evidence == Evidence::extension);
    auto empty = sniff({}, "a/b/c.flac");
    assert(empty.kind == Kind::flac && empty.evidence == Evidence::extension);
    auto none = sniff(std::string(64, '\x01'), "README");
    assert(none.kind == Kind::unknown && none.evidence == Evidence::none);
    assert(sniff(std::string(64, '\x01'), "dir.mp3/file").kind == Kind::unknown);

    // Containers and archives, including the RAR4/RAR5 split and offset magic.
    assert(sniff(std::string("RIFF\0\0\0\0WAVE", 12), "x").kind == Kind::wave);
    assert(sniff(std::string("RF64\0\0\0\0WAVE", 12), "x").kind == Kind::wave);
    assert(sniff(std::string("RIFF\0\0\0\0AVI ", 12), "x").kind == Kind::unknown);
    assert(sniff("OggS\0\x02", "x").kind == Kind::ogg);
    assert(sniff(std::string("\0\0\0\x20" "ftypM4A ", 12), "x").kind == Kind::mp4);
    assert(sniff(std::string("FORM\0\0\0\0AIFF", 12), "x").kind == Kind::aiff);
    assert(sniff(std::string("Rar!\x1a\x07\x00", 7), "x.zip").kind == Kind::rar4);
    assert(sniff(std::string("Rar!\x1a\x07\x01\x00", 8), "x").kind == Kind::rar5);
    assert(sniff(std::string("7z\xbc\xaf\x27\x1c", 6), "x").kind == Kind::seven_zip);
    assert(sniff(std::string("PK\x03\x04", 4), "x").kind == Kind::zip);

    // Registry: archive host-reader types are data, not call-site literals. (Decoder startup
    // policy is by member storage for every format; see test_mp3_startup.)
    assert(doujin::content::archive_format(Kind::zip)->unpack_type == "zip");
    assert(doujin::content::archive_format(Kind::zip)->outer_suffix == ".zip");
    assert(doujin::content::archive_format(Kind::rar5)->unpack_type == "rar");
    assert(doujin::content::archive_format(Kind::flac) == nullptr);
    assert(doujin::content::name(Kind::rar5) == "rar5");
    // An outer address says which of foobar2000's archive readers takes it: every format in the table, no other.
    using doujin::content::archive_format_of_address;
    using doujin::content::archive_format_named;
    assert(archive_format_of_address("doujinarchive://6162.zip") && archive_format_of_address("doujinarchive://6162.zip")->unpack_type == "zip");
    assert(archive_format_of_address("doujinarchive://6162.7z") && archive_format_of_address("doujinarchive://6162.7z")->unpack_type == "7z");
    assert(archive_format_of_address("doujinarchive://6162.rar") && archive_format_of_address("doujinarchive://6162.rar")->unpack_type == "rar");
    assert(archive_format_of_address("doujinarchive://6162.flac") == nullptr);
    assert(archive_format_of_address("doujinarchive://6162") == nullptr);
    assert(archive_format_of_address(".7z") == nullptr);  // a suffix alone names nothing
    assert(archive_format_named("7z") && archive_format_named("7z")->outer_suffix == ".7z");
    assert(archive_format_named("rar") && archive_format_named("rar")->unpack_type == "rar");
    assert(archive_format_named("file") == nullptr);

    // Catalog probe routes MP3 by content: a mislabelled MP3 is parsed and flagged...
    auto mislabelled = doujin::catalog_audio_prefix(id3v2(10) + mpeg_frames(2), ".flac", 5000);
    assert(mislabelled.contains("extension_mismatch"));
    assert(mislabelled["extension_mismatch"]["content"] == "mp3");
    assert(mislabelled["extension_mismatch"]["extension"] == "flac");
    // ...and a non-audio body named .mp3 is no longer handed to the MP3 parser.
    auto zip_named_mp3 = doujin::catalog_audio_prefix(std::string("PK\x03\x04", 4) + std::string(60, '\0'), ".mp3", 64);
    assert(zip_named_mp3["prefix_status"] == "no supported audio header in probe");
    // Correctly named MP3 output is unchanged (no mismatch key added).
    assert(!doujin::catalog_audio_prefix(mpeg_frames(2), ".mp3", 834).contains("extension_mismatch"));

    std::cout << "content kind routing tests passed\n";
    return 0;
}
