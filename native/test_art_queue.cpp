// The cover queue: nothing dropped below the bound, on-screen covers first, one retry.
#include "art_queue.hpp"
#include <array>
#include <cassert>
#include <string>

int main() {
    using doujin::art_queue::Queue;
    Queue queue;
    for (std::int64_t id = 1; id <= 200; ++id) assert(queue.push(id, ""));
    assert(queue.size() == 200);              // nothing dropped
    assert(!queue.push(10, ""));              // asked for once
    assert(queue.size() == 200);
    assert(queue.pop()->id == 1 && queue.pop()->id == 2);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty; in the order asked

    // Covers on screen go first, in the order given; ids not queued are ignored.
    const std::array<std::int64_t, 3> visible{150, 10, 999};
    queue.promote(visible);
    assert(queue.pop()->id == 150 && queue.pop()->id == 10 && queue.pop()->id == 3);  // NOLINT(bugprone-unchecked-optional-access): aborts the test if empty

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
