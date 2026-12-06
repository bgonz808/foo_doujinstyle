// A reference's date: a full date from the tags first; a tag year beats an upload date from another year.
#include "reference_projection.hpp"
#include <cassert>
#include <string>

int main() {
    // Titles taken from file names are composed (NFC): macOS archives store ボ as ホ + U+3099.
    // Full-width forms stay as they are (canonical composition only, not NFKC).
    assert(doujin::projection::nfc("\xe3\x83\x9b\xe3\x82\x99\xe3\x83\xbc\xe3\x82\xab\xe3\x83\xab") ==
           "\xe3\x83\x9c\xe3\x83\xbc\xe3\x82\xab\xe3\x83\xab");
    assert(doujin::projection::nfc("\xef\xbc\x88MV Edit\xef\xbc\x89") == "\xef\xbc\x88MV Edit\xef\xbc\x89");
    // A reference keeps the identity it was first published under: for an unflagged UTF-8 name that
    // is the CP437 reading of its bytes (e5 b7 a1 -> "σ╖í"), so a better decoding reuses the file.
    assert(doujin::projection::legacy_name("Album/\xe5\xb7\xa1.m4a",
               {{"raw", "416c62756d2fe5b7a12e6d3461"}, {"encoding", "utf-8-inferred"}}) ==
           "Album/\xcf\x83\xe2\x95\x96\xc3\xad.m4a");
    using doujin::projection::release_date;
    const nlohmann::ordered_json listed{{"listed_at", "2019-08-03"}};
    const nlohmann::ordered_json none = nlohmann::ordered_json::object();

    const auto year = release_date(listed, none, "2014", {});
    assert(year.first == "2014" && year.second == "Embedded");

    const auto same_year = release_date(listed, none, "2019", {});
    assert(same_year.first == "2019-08-03" && same_year.second == "DoujinStyle date added");

    const auto untagged = release_date(listed, none, "", {});
    assert(untagged.first == "2019-08-03");

    const auto full = release_date(listed, none, "2014-12-29", {});
    assert(full.first == "2014-12-29" && full.second == "Embedded");
}
