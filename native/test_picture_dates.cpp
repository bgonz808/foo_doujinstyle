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
}
