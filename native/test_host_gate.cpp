// Connections per host: a cap that halves when the host asks us to slow down and grows back on success.
#include "host_gate.hpp"
#include <cassert>
#include <chrono>
#include <stop_token>
#include <thread>

int main() {
    using doujin::host::Gate;
    using doujin::host::retry_after_seconds;

    // Retry-After as delay-seconds (RFC 9110 10.2.3); a date or junk falls back to our own backoff.
    assert(retry_after_seconds("120").value_or(0) == 120);
    assert(retry_after_seconds(" 5 ").value_or(0) == 5);
    assert(!retry_after_seconds("Wed, 21 Oct 2026 07:28:00 GMT"));
    assert(!retry_after_seconds(""));
    assert(!retry_after_seconds("-3"));

    doujin::host::Settings settings;
    settings.connections = 4;
    Gate gate(settings);
    double now = 1000;

    // Up to the cap per host; other hosts are separate; a release frees a slot.
    for (int i = 0; i < 4; ++i) assert(gate.try_acquire("MediaFire", now));
    assert(!gate.try_acquire("MediaFire", now));
    assert(gate.try_acquire("MEGA", now));
    gate.release("MediaFire");
    assert(gate.try_acquire("MediaFire", now));

    // Rate limited: the cap halves and nothing new starts until the host's delay has passed.
    for (int i = 0; i < 4; ++i) gate.release("MediaFire");
    gate.rate_limited("MediaFire", 30.0, now);
    assert(gate.limit("MediaFire") == 2);
    assert(!gate.try_acquire("MediaFire", now + 29));
    assert(gate.try_acquire("MediaFire", now + 31));
    // Without a Retry-After, our own backoff doubles from min_backoff, up to max_backoff.
    gate.release("MediaFire");
    gate.rate_limited("MediaFire", std::nullopt, now + 40);
    assert(gate.limit("MediaFire") == 1);
    assert(!gate.try_acquire("MediaFire", now + 40 + settings.min_backoff - 0.1));
    assert(gate.try_acquire("MediaFire", now + 40 + settings.min_backoff + 0.1));
    gate.release("MediaFire");
    gate.rate_limited("MediaFire", std::nullopt, now + 50);
    assert(!gate.try_acquire("MediaFire", now + 50 + 2 * settings.min_backoff - 0.1));

    // Each success grows the cap back by one, up to the setting; a success also resets the backoff.
    gate.succeeded("MediaFire");
    gate.succeeded("MediaFire");
    gate.succeeded("MediaFire");
    gate.succeeded("MediaFire");
    assert(gate.limit("MediaFire") == 4);
    gate.succeeded("MediaFire");
    assert(gate.limit("MediaFire") == 4);
    assert(gate.limit("unknown.example") == 4);

    // A reader that has waited long enough goes over the cap (paused streams can hold every slot and
    // wait on that very reader), but never while the host's delay runs.
    Gate soft(settings);
    for (int i = 0; i < 4; ++i) assert(soft.try_acquire("direct.example", now));
    assert(!soft.try_acquire("direct.example", now));
    assert(soft.try_acquire("direct.example", now, true));
    soft.rate_limited("direct.example", 10.0, now);
    assert(!soft.try_acquire("direct.example", now + 5, true));
    assert(soft.try_acquire("direct.example", now + 11, true));

    // What the Live page shows per host: requests open, the current limit, seconds of back-off left.
    const auto hosts = soft.snapshot(now + 11);
    assert(hosts.size() == 1 && hosts[0].key == "direct.example" && hosts[0].open == 6 && hosts[0].limit == 2);
    assert(hosts[0].waiting == 0);
    soft.rate_limited("direct.example", 4.0, now + 12);
    assert(soft.snapshot(now + 13)[0].waiting == 3);

    // Waiting for a slot: asleep until one frees, the host's delay ends, the grace passes or a stop request.
    using namespace std::chrono_literals;
    using Clock = std::chrono::steady_clock;
    doujin::host::Settings one;
    one.connections = 1;
    {
        Gate slots(one);
        std::stop_source stop;
        assert(slots.acquire("h", stop.get_token()));  // a free slot is taken at once
        std::jthread releaser([&] {
            std::this_thread::sleep_for(20ms);
            slots.release("h");
        });
        const auto began = Clock::now();
        assert(slots.acquire("h", stop.get_token(), 60));  // woken by the release, long before the grace
        assert(Clock::now() - began < 5s);
        assert(slots.snapshot(Gate::now())[0].open == 1);
    }
    {
        Gate slots(one);
        std::stop_source stop;
        assert(slots.acquire("h", stop.get_token()));
        std::jthread stopper([&] {
            std::this_thread::sleep_for(20ms);
            stop.request_stop();
        });
        const auto began = Clock::now();
        assert(!slots.acquire("h", stop.get_token(), 60));  // a stop request ends the wait without a slot
        assert(Clock::now() - began < 5s);
        assert(slots.snapshot(Gate::now())[0].open == 1);
    }
    {
        Gate slots(one);
        std::stop_source stop;
        assert(slots.acquire("h", stop.get_token()));
        const auto began = Clock::now();
        assert(slots.acquire("h", stop.get_token(), 0.05));  // past the cap once the grace has passed
        assert(Clock::now() - began >= 50ms);
        assert(slots.snapshot(Gate::now())[0].open == 2);
    }
    {
        Gate slots(one);
        std::stop_source stop;
        slots.rate_limited("h", 0.05, Gate::now());  // the host asked for a delay: a free slot still waits for it
        const auto began = Clock::now();
        assert(slots.acquire("h", stop.get_token(), 0));
        assert(Clock::now() - began >= 40ms);
    }
    {
        Gate slots(one);
        std::stop_source stop;
        assert(slots.acquire("h", stop.get_token()));
        doujin::host::Settings two;
        two.connections = 2;
        std::jthread raiser([&] {
            std::this_thread::sleep_for(20ms);
            slots.configure(two);
            slots.succeeded("h");  // a success raises the host's limit toward the setting
        });
        const auto began = Clock::now();
        assert(slots.acquire("h", stop.get_token(), 60));  // woken by the raised limit
        assert(Clock::now() - began < 5s);
    }
}
