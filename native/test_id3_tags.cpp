// ID3v2 tags as foobar2000 reads them: dates, and "number/total" split into number and total.
#include "audio_prefix.hpp"
#include <cassert>
#include <string>

namespace {
std::string frame(std::string_view id, std::string_view text, int version) {
    const auto size = static_cast<std::uint32_t>(text.size() + 1);
    std::string bytes(id);
    if (version == 4) {
        for (int shift = 21; shift >= 0; shift -= 7) bytes += static_cast<char>((size >> shift) & 0x7f);
    } else {
        for (int shift = 24; shift >= 0; shift -= 8) bytes += static_cast<char>((size >> shift) & 0xff);
    }
    bytes += std::string("\0\0\0", 3);  // flags, then ISO-8859-1
    return bytes + std::string(text);
}

std::string tag(const std::string& frames, int version) {
    const auto size = static_cast<std::uint32_t>(frames.size());
    std::string bytes = "ID3";
    bytes += static_cast<char>(version);
    bytes += std::string("\0\0", 2);
    for (int shift = 21; shift >= 0; shift -= 7) bytes += static_cast<char>((size >> shift) & 0x7f);
    return bytes + frames;
}

std::string text(const nlohmann::json& tags, const char* name) {
    return tags.contains(name) ? tags.at(name).at(0).get<std::string>() : std::string{};
}
}  // namespace

int main() {
    const auto v3 = tag(frame("TIT2", "Selfish Gene", 3) + frame("TYER", "2014", 3) + frame("TRCK", "2/14", 3) +
                        frame("TPOS", "1/1", 3), 3);
    const auto three = doujin::catalog_audio_prefix(v3, ".mp3", v3.size() + 1000);
    const auto& tags = three.at("tags");
    assert(text(tags, "TITLE") == "Selfish Gene");
    assert(text(tags, "DATE") == "2014");
    assert(text(tags, "TRACKNUMBER") == "2" && text(tags, "TOTALTRACKS") == "14");
    assert(text(tags, "DISCNUMBER") == "1" && text(tags, "TOTALDISCS") == "1");

    const auto v4 = tag(frame("TDRC", "2014-12-29", 4) + frame("TRCK", "7", 4), 4);
    const auto four = doujin::catalog_audio_prefix(v4, ".mp3", v4.size() + 1000);
    assert(text(four.at("tags"), "DATE") == "2014-12-29");
    assert(text(four.at("tags"), "TRACKNUMBER") == "7" && !four.at("tags").contains("TOTALTRACKS"));
    // A FLAC file that begins with an ID3v2 tag is still FLAC: its length and format are read from behind the tag.
    std::string stream = "fLaC";
    stream += std::string("\x80\0\0\x22", 4);                    // last block, STREAMINFO, 34 bytes
    stream += std::string("\x10\0\x10\0\0\0\0\0\0\0", 10);       // block and frame sizes
    stream += std::string("\x0a\xc4\x42\xf0\0\x0a\xc4\x40", 8);  // 44100 Hz, 2 channels, 16 bits, 705600 samples
    stream += std::string(16, '\0');                             // MD5
    const auto led = tag(frame("TIT2", "Child of Are", 3), 3) + stream;
    const auto behind = doujin::catalog_audio_prefix(led, ".flac", led.size() + 1000);
    assert(behind.contains("metadata") && behind.at("metadata").at("codec") == "FLAC");
    assert(behind.at("metadata").at("sample_rate_hz") == 44100 && behind.at("metadata").at("duration_seconds") == 16.0);
    assert(!behind.contains("extension_mismatch") && !behind.contains("prefix_status"));
    assert(doujin::content::sniff(led, "a.flac").kind == doujin::content::Kind::flac);
    assert(doujin::content::sniff(led, "a.mp3").extension_conflict());
}
