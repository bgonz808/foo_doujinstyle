// A picture the site does not have is remembered for a week, by a marker file.
#include "art_queue.hpp"
#include "picture_absence.hpp"
#include <cassert>
#include <filesystem>

int main() {
    namespace fs = std::filesystem;
    using namespace doujin::picture_absence;
    assert(marker("1722") == "1722.none");
    const auto folder = fs::temp_directory_path() / "doujin-picture-absence-test";
    fs::remove_all(folder);
    fs::create_directories(folder);
    const auto file = folder / marker("1722");
    assert(!recent(file));
    mark(file);
    assert(fs::is_regular_file(file) && recent(file));
    // Older than the week, or dated in the future: not held.
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(24 * 8));
    assert(!recent(file));
    fs::last_write_time(file, fs::file_time_type::clock::now() + std::chrono::hours(2));
    assert(!recent(file));
    // How long is the listener's to set, and applies to what is already kept: two days old is held for a week and
    // for a month, not for a day.
    fs::last_write_time(file, fs::file_time_type::clock::now() - std::chrono::hours(48));
    assert(recent(file) && recent(file, days(30)) && !recent(file, days(1)));
    assert(days(7) == kept && days(1) == std::chrono::hours(24) && days(0) == std::chrono::hours(24) &&
           days(-3) == std::chrono::hours(24) && days(100000) == std::chrono::hours(24 * 365));
    // Marking again brings it back to now.
    mark(file);
    assert(recent(file));
    fs::remove_all(folder);

    // In the worker's queue a picture the site does not have is settled at once; any other failure is tried once more.
    doujin::art_queue::Queue queue;
    assert(queue.push(1, "") && queue.push(2, ""));
    const auto first = queue.pop();
    assert(first && first->id == 1);
    queue.finished(1, false, true);
    const auto second = queue.pop();
    assert(second && second->id == 2);
    queue.finished(2, false);
    const auto again = queue.pop();
    assert(again && again->id == 2);
    queue.finished(2, false);
    assert(!queue.pop());
}
