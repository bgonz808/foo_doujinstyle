#include "picture_dates.hpp"

#include <cassert>
#include <filesystem>

int main(int argc, char** argv) {
    namespace dates = doujin::picture_dates;
    const auto folder = argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::temp_directory_path();
    const auto file = folder / "picture-dates-test.sqlite";
    std::filesystem::remove(file);
    auto db = doujin::connect(file.string(), SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);

    // What the site said of a picture when it was fetched is kept by the picture's name, and replaced by what it
    // says next time.
    assert((dates::known(db.get(), "15234.jpg") == dates::Known{}));
    dates::keep(db.get(), "15234.jpg", {"Wed, 16 Jun 2021 03:37:38 GMT", ""}, 100);
    assert((dates::known(db.get(), "15234.jpg") == dates::Known{"Wed, 16 Jun 2021 03:37:38 GMT", ""}));
    assert((dates::known(db.get(), "15235.jpg") == dates::Known{}));
    dates::keep(db.get(), "15234.jpg", {"Thu, 17 Jun 2021 00:00:00 GMT", "\"abc\""}, 200);
    assert((dates::known(db.get(), "15234.jpg") == dates::Known{"Thu, 17 Jun 2021 00:00:00 GMT", "\"abc\""}));
    // Nothing said, nothing kept: an earlier record is not wiped by an answer that carried no date.
    dates::keep(db.get(), "15234.jpg", {}, 300);
    assert((dates::known(db.get(), "15234.jpg") == dates::Known{"Thu, 17 Jun 2021 00:00:00 GMT", "\"abc\""}));

    // Asking again says what we hold, so that the site can answer "not modified" with nothing else.
    assert(dates::conditions({}).empty());
    assert(dates::conditions({"Wed, 16 Jun 2021 03:37:38 GMT", ""}) == "If-Modified-Since: Wed, 16 Jun 2021 03:37:38 GMT\r\n");
    assert(dates::conditions({"Wed, 16 Jun 2021 03:37:38 GMT", "\"abc\""}) ==
           "If-None-Match: \"abc\"\r\nIf-Modified-Since: Wed, 16 Jun 2021 03:37:38 GMT\r\n");
    // A weak label is not sent back, and nothing that could start a header of its own.
    assert(dates::conditions({"", "W/\"abc\""}).empty());
    assert(dates::conditions({"Wed\r\nX-Evil: 1", "\"a\nb\""}).empty());
    assert(dates::conditions({std::string(600, 'a'), ""}).empty());

    // The page a picture is asked for from: the release's own page, which does not move; the front page for the
    // site's own icon.
    assert(dates::referrer(15234) == "https://doujinstyle.com/?p=page&type=1&id=15234");
    assert(dates::referrer(0) == "https://doujinstyle.com/");

    // A release the site has no picture for is kept in the catalog with when the site said so.
    namespace absent = dates::absent;
    const std::int64_t day = 86400, now = 2'000'000'000;
    assert(!absent::recent(db.get(), 1722, now));
    absent::mark(db.get(), 1722, now - 2 * day);
    assert(absent::recent(db.get(), 1722, now) && !absent::recent(db.get(), 1723, now));
    // How long is the listener's to set, and applies to what is already kept; a time after now is not held.
    assert(absent::recent(db.get(), 1722, now, doujin::picture_absence::days(30)));
    assert(!absent::recent(db.get(), 1722, now, doujin::picture_absence::days(1)));
    assert(!absent::recent(db.get(), 1722, now + 8 * day));
    assert(!absent::recent(db.get(), 1722, now - 3 * day));
    absent::mark(db.get(), 1722, now);
    assert(absent::recent(db.get(), 1722, now, doujin::picture_absence::days(1)));

    // Marker files written before the catalog held this are taken in with their own dates, and left where they are:
    // nothing is asked of the site again because the record moved.
    namespace fs = std::filesystem;
    const auto markers = folder / "picture-absent-markers";
    fs::remove_all(markers);
    fs::create_directories(markers);
    const auto file_time = [](std::int64_t ago) { return fs::file_time_type::clock::now() - std::chrono::seconds(ago); };
    const auto real_now = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    doujin::picture_absence::mark(markers / "2164.none");
    fs::last_write_time(markers / "2164.none", file_time(3 * day));
    doujin::picture_absence::mark(markers / "3094.none");
    fs::last_write_time(markers / "3094.none", file_time(40 * day));
    doujin::picture_absence::mark(markers / "1350.none");
    fs::last_write_time(markers / "1350.none", file_time(-2 * day));  // dated after now: not believed
    doujin::picture_absence::mark(markers / "1722.none");
    fs::last_write_time(markers / "1722.none", file_time(5 * day));
    absent::mark(db.get(), 1722, real_now - day);                     // the catalog already says more
    doujin::picture_absence::mark(markers / "cover.none");
    doujin::picture_absence::mark(markers / "77.jpg");
    assert(absent::adopt(db.get(), markers, real_now) == 2);
    assert(absent::recent(db.get(), 2164, real_now) && !absent::recent(db.get(), 2164, real_now, doujin::picture_absence::days(2)));
    assert(!absent::recent(db.get(), 3094, real_now) && absent::recent(db.get(), 3094, real_now, doujin::picture_absence::days(60)));
    assert(!absent::recent(db.get(), 1350, real_now, doujin::picture_absence::days(365)));
    assert(absent::recent(db.get(), 1722, real_now, doujin::picture_absence::days(2)));
    assert(!absent::recent(db.get(), 77, real_now));
    assert(absent::adopt(db.get(), markers, real_now) == 0);          // a second time takes nothing
    assert(fs::is_regular_file(markers / "2164.none"));
    assert(absent::adopt(db.get(), folder / "no-such-folder", real_now) == 0);
    fs::remove_all(markers);
}
