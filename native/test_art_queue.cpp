// The cover queue (owner, 2026-12-05: "Any idea why some of these thumbnails don't show up?"): the
// worker dropped every cover asked for while 64 were waiting, so a search streaming 20 results a page
// lost covers for good (31077-31081 among them). Now nothing is dropped below an adversarial bound,
// a cover is asked for once, covers on screen go first, and a failed fetch is tried once more.
#include "art_queue.hpp"
#include <array>
#include <cassert>
#include <string>

int main() {
    using doujin::art_queue::Queue;
    Queue queue;
    for (std::int64_t id = 1; id <= 200; ++id) assert(queue.push(id, ""));
    assert(queue.size() == 200);              // nothing dropped at 64
    assert(!queue.push(10, ""));              // asked for once
    assert(queue.size() == 200);
    assert(queue.pop()->id == 1 && queue.pop()->id == 2);  // in the order asked

    // Covers on screen go first, in the order given; ids not queued are ignored.
    const std::array<std::int64_t, 3> visible{150, 10, 999};
    queue.promote(visible);
    assert(queue.pop()->id == 150 && queue.pop()->id == 10 && queue.pop()->id == 3);

    // A failure is tried once more, at the back; a second failure gives up; a success is final.
    queue.finished(1, false);
    queue.finished(2, true);
    assert(!queue.push(2, ""));               // fetched already
    std::int64_t last = 0;
    while (const auto task = queue.pop()) last = task->id;
    assert(last == 1);                         // retried after the rest
    queue.finished(1, false);
    assert(!queue.pop());                      // given up
    assert(!queue.push(1, ""));

    // The bound is for hostile input only.
    static_assert(Queue::most >= 100'000);
}
