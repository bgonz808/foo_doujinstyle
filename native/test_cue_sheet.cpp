#include "cue_sheet.hpp"
#include <cassert>
#include <string>
#include <vector>

int main() {
    using namespace doujin::cue;
    // Text decoding: UTF-8 (BOM stripped) first, CP932 for legacy Japanese sheets, else rejected.
    const auto bom = decode("\xef\xbb\xbfTITLE \"x\"\n");
    assert(bom && bom->encoding == "utf-8" && bom->text == "TITLE \"x\"\n");
    const auto sjis = decode("TITLE \"\x89\xc4\"\n");  // 夏 in CP932
    assert(sjis && sjis->encoding == "cp932" && sjis->text == "TITLE \"\xe5\xa4\x8f\"\n");
    assert(!decode(std::string(64 * 1024 + 1, 'a')));

    const auto sheet = parse(
        "REM GENRE \"Electronic\"\r\nREM DATE 2017\r\nREM DISCNUMBER 2\r\nPERFORMER \"ROMZ RECORD\"\r\n"
        "TITLE \"Summer Tracks\"\r\nCATALOG 4580000000000\r\nFILE \"Summer Tracks Disc-1.wav\" WAVE\r\n"
        "  TRACK 01 AUDIO\r\n    TITLE \"One\"\r\n    PERFORMER \"A\"\r\n    INDEX 01 00:00:00\r\n"
        "  TRACK 02 AUDIO\r\n    TITLE \"Two \\\"quoted\\\"\"\r\n    ISRC JPX000000001\r\n"
        "    INDEX 00 03:10:00\r\n    INDEX 01 03:12:30\r\n"
        "  TRACK 03 AUDIO\r\n    TITLE Three\r\n    INDEX 01 07:00:74\r\n");
    assert(sheet);
    assert(sheet->title == "Summer Tracks" && sheet->performer == "ROMZ RECORD");  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(sheet->genre == "Electronic" && sheet->date == "2017" && sheet->disc_number == 2);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(sheet->catalog == "4580000000000");  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(sheet->files.size() == 1 && sheet->files[0].name == "Summer Tracks Disc-1.wav");  // NOLINT(bugprone-unchecked-optional-access): asserted above
    const auto& tracks = sheet->files[0].tracks;  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(tracks.size() == 3);
    assert(tracks[0].number == 1 && tracks[0].start == 0 && tracks[0].title == "One" && tracks[0].performer == "A");
    assert(tracks[1].start == (3 * 60 + 12) * 75 + 30 && tracks[1].title == "Two \"quoted\"");
    assert(tracks[1].isrc == "JPX000000001" && tracks[1].performer.empty());
    assert(tracks[2].start == 7 * 60 * 75 + 74 && tracks[2].title == "Three");

    // Track belongs to the FILE in effect at its INDEX 01 (noncompliant "gaps appended" sheets).
    const auto multi = parse("FILE \"a.flac\" WAVE\nTRACK 1 AUDIO\nINDEX 01 00:00:00\nTRACK 2 AUDIO\n"
                             "INDEX 00 01:00:00\nFILE \"b.flac\" WAVE\nINDEX 01 00:00:00\n"
                             "TRACK 3 AUDIO\nINDEX 01 02:00:00\n");
    assert(multi && multi->files.size() == 2);
    assert(multi->files[0].tracks.size() == 1 && multi->files[1].tracks.size() == 2);  // NOLINT(bugprone-unchecked-optional-access): asserted above
    assert(multi->files[1].tracks[0].number == 2 && multi->files[1].tracks[0].start == 0);  // NOLINT(bugprone-unchecked-optional-access): asserted above

    // Malformed sheets are rejected, never guessed.
    for (const char* bad : {"TRACK 01 AUDIO\nINDEX 01 00:00:00\n",                  // no FILE
                            "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:60:00\n",  // seconds
                            "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:75\n",  // frames
                            "FILE \"a\" WAVE\nTRACK 01 AUDIO\nINDEX 01 01:00:00\nTRACK 02 AUDIO\nINDEX 01 00:30:00\n",
                            "FILE \"a\" WAVE\nTRACK 01 AUDIO\n",                      // no INDEX 01
                            "FILE \"a\" WAVE\nTRACK 100 AUDIO\nINDEX 01 00:00:00\n",
                            "FILE \"unterminated WAVE\nTRACK 01 AUDIO\nINDEX 01 00:00:00\n"})
        assert(!parse(bad));
    std::string many = "FILE \"a\" WAVE\n";
    for (int i = 1; i <= 100; ++i)
        many += "TRACK " + std::to_string(i % 99 + 1) + " AUDIO\nINDEX 01 " + std::to_string(i) + ":00:00\n";
    assert(!parse(many));

    // FILE names resolve against inventory paths relative to the sheet, without escaping it.
    const std::vector<std::string> members{"Album/disc.flac", "Album/Sub/x.flac", "Album/notes.txt", "other.flac"};
    assert(resolve("Album/disc.cue", "disc.flac", members) == "Album/disc.flac");
    assert(resolve("Album/disc.cue", "DISC.FLAC", members) == "Album/disc.flac");
    assert(resolve("Album/disc.cue", "disc.wav", members) == "Album/disc.flac");  // same stem, audio
    assert(resolve("Album/disc.cue", "sub\\x.flac", members) == "Album/Sub/x.flac");
    assert(!resolve("Album/disc.cue", "notes.wav", members));                       // stem is not audio
    assert(!resolve("Album/disc.cue", "../other.flac", members));
    assert(!resolve("Album/disc.cue", "missing.flac", members));
}
