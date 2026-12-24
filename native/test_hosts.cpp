// The hosts we read are rows of one table: what the rest of the code asks of a host it asks here.
#include "hosts.hpp"
#include <cassert>
#include <string>

int main() {
    using namespace doujin::hosts;

    // A host name belongs to a family; the catalog keeps the family. A name we do not read is its own family.
    assert(family("www.mediafire.com") == "mediafire.com" && family("download1234.mediafire.com") == "mediafire.com");
    assert(family("mediafire.com") == "mediafire.com");
    assert(family("mega.nz") == "mega.nz" && family("www.mega.nz") == "mega.nz" && family("mega.co.nz") == "mega.nz");
    assert(family("drive.google.com") == "drive.google.com" && family("notmediafire.com") == "notmediafire.com");
    assert(family("evilmega.nz") == "evilmega.nz");

    // What is read, by family.
    assert(of("mediafire.com") && of("mega.nz") && !of("drive.google.com") && !of("www.mediafire.com") && !of(""));
    assert(of("mediafire.com")->label == std::string_view("MediaFire") && of("mega.nz")->label == std::string_view("MEGA"));
    assert(reads("mediafire.com") && reads("mega.nz") && !reads("example.com"));

    // Whether a link of a family is one we can read: the family's own rule.
    assert(readable("mediafire.com", "https://www.mediafire.com/file/abc/x.zip/file"));
    assert(readable("mediafire.com", "https://download99.mediafire.com/abc/x.zip"));
    assert(!readable("mediafire.com", "https://example.com/file/abc/x.zip/file"));
    // What follows a '#' is not part of a MediaFire file's address.
    assert(readable("mediafire.com", "https://www.mediafire.com/file/abc/x%20#1.zip/file"));
    const std::string mega = "https://mega.nz/file/PublicID#" + std::string(43, 'A');
    assert(readable("mega.nz", mega));
    // A MEGA folder is read too: the folder, or a folder or a file inside it.
    const std::string folder = "https://mega.nz/folder/FolderID#" + std::string(22, 'A');
    assert(readable("mega.nz", folder) && readable("mega.nz", folder + "/folder/SubSubID") &&
           readable("mega.nz", folder + "/file/FileFile") && !readable("mega.nz", "https://mega.nz/folder/FolderID"));
    assert(!readable("mega.nz", "https://mega.nz/file/PublicID"));
    assert(!readable("drive.google.com", "https://drive.google.com/file/d/abc/view"));
    assert(!readable("mediafire.com", "not a url"));

    // The lists the catalog's queries are written with come from the table, in the order copies are tried.
    assert(families_sql() == "('mediafire.com','mega.nz','files.catbox.moe')");
    assert(order_sql("c.host") ==
           "CASE c.host WHEN 'mediafire.com' THEN 0 WHEN 'mega.nz' THEN 1 WHEN 'files.catbox.moe' THEN 2 ELSE 3 END");

    // A host whose link is the file itself is a row of data: its name, and nothing to resolve or decode.
    assert(family("files.catbox.moe") == "files.catbox.moe" && reads("files.catbox.moe"));
    assert(family("catbox.moe") == "catbox.moe" && family("evil.files.catbox.moe") == "evil.files.catbox.moe");
    assert(of("files.catbox.moe")->resolve == Resolve::link && of("files.catbox.moe")->ranges == Ranges::header &&
           of("files.catbox.moe")->decode == Decode::none);
    assert(readable("files.catbox.moe", "https://files.catbox.moe/abc123.zip"));
    assert(!readable("files.catbox.moe", "http://files.catbox.moe/abc123.zip"));
    assert(!readable("files.catbox.moe", "https://files.catbox.moe/"));
    assert(!readable("files.catbox.moe", "https://files.catbox.moe/a/b.zip"));
    assert(!readable("files.catbox.moe", "https://files.catbox.moe/abc123.zip?x=1"));
    assert(!readable("files.catbox.moe", "https://files.catbox.moe.example.com/abc123.zip"));
    assert(!readable("files.catbox.moe", "https://user@files.catbox.moe/abc123.zip"));
    assert(!readable("mediafire.com", "https://files.catbox.moe/abc123.zip"));
    // Such an address is asked for as it is; a host with a page or an API in front of its files is not.
    assert(plain_file("https://files.catbox.moe/abc123.zip") && !plain_file("https://files.catbox.moe/a/b.zip"));
    assert(!plain_file("https://www.mediafire.com/file/abc/x.zip/file") && !plain_file("https://example.com/abc123.zip"));
    assert(!plain_file("https://download99.mediafire.com/abc/x.zip") && !plain_file("not a url"));

    // A link written as plain http to a host name we read is the same address over https; no other is.
    assert(https_only_name("mediafire.com") && https_only_name("www.mediafire.com") && https_only_name("mega.nz") &&
           https_only_name("www.mega.nz") && https_only_name("mega.co.nz"));
    assert(!https_only_name("download1.mediafire.com") && !https_only_name("example.com"));

    // How a host is read: where its file's address comes from, how a range is asked for, what is done to the bytes.
    assert(of("mediafire.com")->resolve == Resolve::share_page && of("mediafire.com")->ranges == Ranges::header &&
           of("mediafire.com")->decode == Decode::none);
    assert(of("mega.nz")->resolve == Resolve::api && of("mega.nz")->ranges == Ranges::address &&
           of("mega.nz")->decode == Decode::mega);
}
