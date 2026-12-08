#pragma once
// Waits that end on a stop request instead of waking periodically to look for one.
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stop_token>

namespace doujin::stop {

// Sleeps until `until`; false when a stop request ended it first.
inline bool sleep_until(const std::stop_token& stop, std::chrono::steady_clock::time_point until) {
    std::mutex mutex;
    std::condition_variable_any wake;
    std::unique_lock lock(mutex);
    wake.wait_until(lock, stop, until, [] { return false; });
    return !stop.stop_requested();
}

// Waits under `lock` until `ready()`; false when a stop request ended it first. The lock is held on return.
template <typename Lock, typename Ready>
bool wait(std::condition_variable_any& changed, Lock& lock, const std::stop_token& stop, Ready ready) {
    return changed.wait(lock, stop, ready);
}

} // namespace doujin::stop
