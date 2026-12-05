// Requests to one destination are spaced out (owner decisions 2026-12-05): DoujinStyle gets at most
// a few requests a second, shared by search pages, release pages and download-link requests from
// every worker thread - a gentle, steady pace instead of bursts.
#include "request_pacer.hpp"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <set>
#include <thread>
#include <vector>

int main() {
    using namespace std::chrono_literals;
    using doujin::Pacer;
    using Clock = Pacer::Clock;
    const auto t0 = Clock::time_point{} + 1h;

    // Back-to-back asks get slots one interval apart; a later ask after a quiet spell goes at once.
    Pacer pacer(300ms);
    assert(pacer.reserve(t0) == t0);
    assert(pacer.reserve(t0) == t0 + 300ms);
    assert(pacer.reserve(t0 + 10ms) == t0 + 600ms);
    assert(pacer.reserve(t0 + 5s) == t0 + 5s);
    assert(pacer.reserve(t0 + 5s + 100ms) == t0 + 5s + 300ms);

    // Shared by threads: every slot distinct and at least an interval from the next.
    Pacer shared(250ms);
    std::vector<Clock::time_point> slots(40);
    {
        std::vector<std::jthread> threads;
        for (std::size_t i = 0; i < slots.size(); ++i)
            threads.emplace_back([&, i] { slots[i] = shared.reserve(t0); });
    }
    std::sort(slots.begin(), slots.end());
    assert(slots.front() == t0);
    for (std::size_t i = 1; i < slots.size(); ++i) assert(slots[i] - slots[i - 1] == 250ms);

    // DoujinStyle's pace: a named rate, as an interval.
    // Owner decision 2026-12-05: "6 per second burst is admissible for Doujinstyle".
    static_assert(doujin::site_requests_per_second == 6);
    assert(doujin::site_pacer().interval() == std::chrono::duration_cast<Clock::duration>(1s) / doujin::site_requests_per_second);

    // wait() sleeps until the reserved slot.
    Pacer quick(20ms);
    const auto start = Clock::now();
    quick.wait();
    quick.wait();
    quick.wait();
    assert(Clock::now() - start >= 40ms);

    // Images keep their own lane (owner, 2026-12-05: a search page's 20 covers load in a fifth of a
    // second in a browser - "1/5 of a second for 20 is 100 per second"): 100 a second, apart from
    // the 6 a second for pages.
    static_assert(doujin::image_requests_per_second == 100);
    assert(&doujin::image_pacer() != &doujin::site_pacer());
    assert(doujin::image_pacer().interval() * doujin::image_requests_per_second <= std::chrono::seconds(1));
    assert(doujin::site_image("https://doujinstyle.com/thumbs/31077.jpg"));
    assert(doujin::site_image("https://doujinstyle.com/covers/31335.png"));
    assert(!doujin::site_image("https://doujinstyle.com/?p=page&type=1&id=31077"));
    assert(!doujin::site_image("https://doujinstyle.com/thumbs/../?p=home"));
    assert(!doujin::site_image("https://example.com/thumbs/1.jpg"));
}
