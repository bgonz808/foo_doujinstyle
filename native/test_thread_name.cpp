// Thread attribution: every long-lived component/worker thread is named foo_doujinstyle::<role>
// so debuggers, WPA/ETW and Process Explorer attribute CPU and waits to this plugin.
#include "thread_name.hpp"
#include <cassert>
#include <string>

int main() {
    using doujin::thread_name::describe;
    assert(describe("archive-probe") == L"foo_doujinstyle::archive-probe");
    assert(describe("catalog-status") == L"foo_doujinstyle::catalog-status");
    // Roles are short ASCII identifiers; anything else is rejected rather than mangled.
    assert(describe("").empty());
    assert(describe("bad role").empty());
    assert(describe("\xe5\xa4\x8f").empty());
    assert(describe(std::string(49, 'a')).empty());
    // Naming is best effort and never fails the thread (no-op where unsupported).
    doujin::thread_name::set("test");
    doujin::thread_name::set("bad role");
}
