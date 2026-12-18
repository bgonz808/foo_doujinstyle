#include "link_progress.hpp"

#include <cassert>
#include <string>

int main() {
    using doujin::link_progress;
    const std::string address = "https://doujinstyle.com/?p=random";

    // Before the worker has listed anything, the address and that its page is being read.
    assert(link_progress(address, "") == address + "  |  reading the page");
    assert(link_progress(address, "Page 1\n") == address + "  |  reading the page");

    // Releases listed, none with tracks yet.
    const std::string listed = "\x1e" "12\tAlbum A\tArtist\n" "\x1e" "15\tAlbum B\tArtist\n" "\x1e" "19\tAlbum C\tArtist\n";
    assert(link_progress(address, listed) == address + "  |  0 of 3 releases ready");

    // A release is ready once a reference of it is reported; several references of one release count once, and a
    // release listed twice counts once.
    const std::string some = listed + "\x1e" "12\tAlbum A\tArtist\n" + "\x1c" "12\t12-aaaa.djt\n" "\x1c" "12\t12-bbbb.djt\n" "\x1c" "19\t19-cccc.djt\n";
    assert(link_progress(address, some) == address + "  |  2 of 3 releases ready");

    // A line still arriving is not counted, and other lines are ignored.
    assert(link_progress(address, some + "  15   archive committed\n" + "\x1c" "15\t15-dd") == address + "  |  2 of 3 releases ready");
    assert(link_progress(address, some + "\x1c" "15\t15-dddd.djt\r\n") == address + "  |  3 of 3 releases ready");

    // One release.
    assert(link_progress(address, "\x1e" "7\tAlbum\tArtist\n") == address + "  |  0 of 1 release ready");
}
