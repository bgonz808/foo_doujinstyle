#include "archive_progress.hpp"

#include <cassert>
#include <filesystem>

int main(int argc, char** argv) {
    namespace progress = doujin::archive_progress;
    const auto folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    const auto file = folder / "archive-progress-test.sqlite";
    std::filesystem::remove(file);
    auto db = doujin::connect(file.string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    const std::string archive = "https://www.mediafire.com/file/abc/album.zip/file";
    const auto first = progress::version(1000, "\"one\"", "Mon, 01 Jan 2024 00:00:00 GMT");

    // Nothing kept yet, with or without the table.
    assert(progress::load(db.get(), archive, first).empty());

    // What an interrupted pass read comes back for the same archive in the same state.
    const nlohmann::ordered_json read{{"01.mp3", {{"codec", "MP3"}}}, {"02.mp3", {{"prefix_status", "no supported audio header in probe"}}}};
    progress::save(db.get(), archive, first, read, 50);
    assert(progress::load(db.get(), archive, first) == read);
    assert(progress::load(db.get(), "https://www.mediafire.com/file/other/b.zip/file", first).empty());

    // A later save replaces it.
    auto more = read;
    more["03.mp3"] = {{"codec", "MP3"}};
    progress::save(db.get(), archive, first, more, 60);
    assert(progress::load(db.get(), archive, first) == more);

    // The archive changed (size, or what the host says identifies it): nothing is reused, and the old progress goes.
    assert(progress::version(1000, "\"one\"", "") != progress::version(1001, "\"one\"", ""));
    assert(progress::version(1000, "\"one\"", "") != progress::version(1000, "\"two\"", ""));
    assert(progress::version(1000, "", "a") != progress::version(1000, "", "b"));
    const auto changed = progress::version(1000, "\"two\"", "Mon, 01 Jan 2024 00:00:00 GMT");
    assert(progress::load(db.get(), archive, changed).empty());
    assert(progress::load(db.get(), archive, first).empty());

    // Indexed: nothing is left behind.
    progress::save(db.get(), archive, first, read, 70);
    progress::clear(db.get(), archive);
    assert(progress::load(db.get(), archive, first).empty());
    progress::clear(db.get(), archive);
}
