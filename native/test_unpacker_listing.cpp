// An archive that only foobar2000's archive unpacker reads is listed by the player; the worker keeps the list and
// publishes its audio members as tracks named by member, with no place of their own.
#include "unpacker_listing.hpp"
#include "reference_projection.hpp"

#include <cassert>
#include <stdexcept>
#include <string>

namespace {
bool has_line(const std::string& text, const std::string& line) { return ("\n" + text).find("\n" + line + "\n") != std::string::npos; }
template <class Fn> bool refused(Fn fn) {
    try { fn(); } catch (const std::runtime_error&) { return true; }
    return false;
}
}  // namespace

int main() {
    using namespace doujin::unpacker_listing;
    const std::vector<Member> members{{"Disc 1/01 a.flac", 50'000'000}, {"Disc 1/cover.jpg", 5'000}, {"Disc 1/02 \xe6\x9b\xb2.ogg", 4'000'000}};

    // The list as it is handed over reads back the same.
    const auto handed = text(members);
    assert(handed == "50000000\tDisc 1/01 a.flac\n5000\tDisc 1/cover.jpg\n4000000\tDisc 1/02 \xe6\x9b\xb2.ogg\n");
    const auto read = parse(handed);
    assert(read.size() == 3 && read[2].path == members[2].path && read[0].size == 50'000'000);
    assert(parse("").empty());
    for (const char* bad : {"12 a.flac\n", "x\ta.flac\n", "12\t\n", "-1\ta.flac\n", "12\ta\x01.flac\n", "12\ta.flac"})
        assert(refused([&] { (void)parse(bad); }));
    assert(refused([] { (void)parse("1\t" + std::string(longest_path + 1, 'a') + "\n"); }));
    std::string many;
    for (std::size_t at = 0; at <= most_members; ++at) many += "1\t" + std::to_string(at) + ".flac\n";
    assert(refused([&] { (void)parse(many); }));

    // What the catalog keeps: the format, every member, and each audio member marked as read when it is played.
    const auto kept = archive("7z", 76'021'400, members);
    assert(kept.is_object() && kept.at("format") == "7z" && kept.at("archive_bytes") == 76'021'400);
    assert(kept.at("audio_members") == 2 && kept.at("inventory").size() == 3);
    assert(kept.at("header_probe_pass_complete") == true && kept.at("listed_by") == "foo_unpack");
    assert(kept.at("audio_probes").size() == 2 &&
           kept.at("audio_probes").at("Disc 1/01 a.flac").at("prefix_status") == "read when played");
    // Only a format the component keeps no member places for is listed this way.
    assert(refused([&] { (void)archive("zip", 1, members); }));
    assert(refused([&] { (void)archive("file", 1, members); }));

    // Its audio members are published as tracks named by member.
    const auto release = nlohmann::ordered_json::parse(
        R"({"id":248,"url":"https://doujinstyle.com/?p=page&type=1&id=248","title":"Album","album":"Album"})");
    const std::string share = "https://www.mediafire.com/file/abc/Album.7z/file";
    const auto no_tracklists = nlohmann::ordered_json::array();
    const doujin::projection::ReleaseProjection projection(release, kept, no_tracklists);
    nlohmann::ordered_json audio;
    for (const auto& item : kept.at("inventory"))
        if (item.at("path") == "Disc 1/01 a.flac") audio = item;
    const auto track_text = projection.descriptor(audio, share);
    assert(has_line(track_text, "URL=" + share) && has_line(track_text, "MEMBER=Disc 1/01 a.flac"));
    assert(has_line(track_text, "ARCHIVE_CONTAINER=7z") && has_line(track_text, "FILENAME=01 a.flac"));
    for (const char* absent : {"MEMBER_DATA", "MEMBER_LOCATOR", "MEMBER_AT", "MEMBER_CODING"})
        assert(track_text.find(absent) == std::string::npos);
    const auto track = doujin::parse_descriptor(track_text);
    assert(track.container == "7z" && track.member == "Disc 1/01 a.flac" && !track.member_data);

    // The address the unpacker is given: the link and the page it came from, in hex, ending as the format's files do.
    assert(doujin::unpacker_listing::address("7z", "https://h/a", "https://s/?p=1") ==
           "doujinarchive://" + doujin::encode_hex("https://h/a") + "." + doujin::encode_hex("https://s/?p=1") + ".7z");
    assert(doujin::unpacker_listing::address("7z", "https://h/a", "") == "doujinarchive://" + doujin::encode_hex("https://h/a") + ".7z");
    assert(doujin::unpacker_listing::address("zip", "https://h/a", "").empty() &&
           doujin::unpacker_listing::address("7z", "ftp://h/a", "").empty());

    // A later inspection of the same archive by the worker, which reads nothing of it, does not lose the list.
    const auto db = doujin::connect(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    doujin::execute(db.get(), "CREATE TABLE copies (id INTEGER PRIMARY KEY,share_url TEXT,host TEXT,offer TEXT,"
                              "archive_checked INTEGER,archive_error TEXT,archive TEXT)");
    doujin::execute(db.get(), "INSERT INTO copies VALUES (7,'https://www.mediafire.com/file/abc/Album.7z/file','mediafire.com','{}',NULL,NULL,NULL)");
    doujin::save_archive(db.get(), {{"id", 7}, {"archive", kept}, {"now", 1000}, {"error", nullptr}});
    doujin::save_archive(db.get(), {{"id", 7}, {"archive", {{"format", "7z"}, {"archive_bytes", 76'021'400}, {"inspection", "No ZIP directory available"}}},
                                    {"now", 2000}, {"error", nullptr}});
    auto stored = doujin::document(db.get(), "SELECT archive FROM copies WHERE id=?", 7);
    assert(stored.is_object() && stored.value("audio_members", 0) == 2 && stored.value("listed_by", std::string()) == "foo_unpack");
    // An archive of another size at the same link is another archive: its list goes.
    doujin::save_archive(db.get(), {{"id", 7}, {"archive", {{"format", "7z"}, {"archive_bytes", 5}}}, {"now", 3000}, {"error", nullptr}});
    stored = doujin::document(db.get(), "SELECT archive FROM copies WHERE id=?", 7);
    assert(stored.is_object() && !stored.contains("audio_members"));
    return 0;
}
