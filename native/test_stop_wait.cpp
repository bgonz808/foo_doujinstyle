// Waits that end on a stop request instead of waking periodically to look for one (#166).
#include "stop_wait.hpp"
#include <atomic>
#include <cassert>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>
#include <thread>

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

int main() {
    // A delay runs its full length when nobody asks to stop.
    {
        std::stop_source source;
        const auto began = Clock::now();
        assert(doujin::stop::sleep_until(source.get_token(), began + 30ms));
        assert(Clock::now() - began >= 30ms);
    }
    // A stop request ends a long delay at once.
    {
        std::stop_source source;
        std::jthread stopper([&] {
            std::this_thread::sleep_for(20ms);
            source.request_stop();
        });
        const auto began = Clock::now();
        assert(!doujin::stop::sleep_until(source.get_token(), began + 60s));
        assert(Clock::now() - began < 5s);
    }
    // A token that already asked to stop does not sleep at all.
    {
        std::stop_source source;
        source.request_stop();
        const auto began = Clock::now();
        assert(!doujin::stop::sleep_until(source.get_token(), began + 60s));
        assert(Clock::now() - began < 5s);
    }
    // Waiting for a condition: wakes when the condition is signalled; a stop request ends it with the condition unmet.
    {
        std::mutex mutex;
        std::condition_variable_any changed;
        bool ready = false;
        std::stop_source source;
        std::jthread signaller([&] {
            std::this_thread::sleep_for(20ms);
            {
                const std::lock_guard lock(mutex);
                ready = true;
            }
            changed.notify_all();
        });
        std::unique_lock lock(mutex);
        assert(doujin::stop::wait(changed, lock, source.get_token(), [&] { return ready; }));
    }
    {
        std::mutex mutex;
        std::condition_variable_any changed;
        std::stop_source source;
        std::jthread stopper([&] {
            std::this_thread::sleep_for(20ms);
            source.request_stop();
        });
        std::unique_lock lock(mutex);
        const auto began = Clock::now();
        assert(!doujin::stop::wait(changed, lock, source.get_token(), [] { return false; }));
        assert(Clock::now() - began < 5s);
        assert(lock.owns_lock());
    }
    return 0;
}
