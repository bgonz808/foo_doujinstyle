// Our menu entries, recognised by label as Windows shows them (the site icon goes beside them).
#include "menu_label.hpp"
#include <cassert>
#include <string>
#include <vector>

int main() {
    using namespace doujin::menu_label;
    // A label as shown: no accelerator marks ("&&" is a literal '&'), nothing after a tab (a shortcut).
    assert(shown("&DoujinStyle") == "DoujinStyle");
    assert(shown("Search &DoujinStyle\xe2\x80\xa6\tCtrl+D") == "Search DoujinStyle\xe2\x80\xa6");
    assert(shown("Rock && Roll") == "Rock & Roll");
    assert(shown("") == "");

    // Our submenu: named DoujinStyle and holding at least one of our entries.
    assert(our_submenu("&DoujinStyle", {"Build seek &index", "Open release"}));
    assert(our_submenu("DoujinStyle", {"Repair metadata"}));
    assert(!our_submenu("DoujinStyle", {"My playlist", "Another"}));  // a playlist folder someone named DoujinStyle
    assert(!our_submenu("DoujinStyle", {}));
    assert(!our_submenu("Doujin&Style tools", {"Open release"}));

    // Our search command, with its ellipsis character, not three dots.
    assert(our_command("Search &DoujinStyle\xe2\x80\xa6"));
    assert(!our_command("Search DoujinStyle..."));
    assert(!our_command("DoujinStyle"));

    // The names the plugin registers are the names recognised.
    assert(our_submenu(std::string(submenu), {std::string(build_seek_index)}));
    assert(our_submenu(std::string(submenu), {std::string(open_release)}));
    assert(our_submenu(std::string(submenu), {std::string(repair_metadata)}));
    assert(our_command(std::string(search)));
}
