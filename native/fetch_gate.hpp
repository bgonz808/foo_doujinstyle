#pragma once
// One archive session owns one transport, so its range requests run one at a time. This gate
// decides who goes next: by reader class (playback start/seek, playback streaming, metadata,
// background), FIFO within a class. Background requests are also capped in size, so a playback
// waiter waits behind at most one small request; only playback windows grow. Whatever any reader
// fetched stays in the shared span cache, so a waiter re-checks the cache before fetching.
#include "archive_range_policy.hpp"
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <utility>

namespace doujin {

enum class ReadClass : std::uint8_t { interactive = 0, streaming = 1, metadata = 2, background = 3 };
enum class ReaderRole : std::uint8_t { playback, metadata, background };

// Largest request a background reader (waveform/analysis decoders, scanners) may make.
inline constexpr std::uint64_t background_window = 256 * 1024;

inline ReadClass read_class(ReaderRole role, std::uint64_t sequential_bytes) {
    switch (role) {
    case ReaderRole::playback: return stored_read_ahead(sequential_bytes) ? ReadClass::streaming : ReadClass::interactive;
    case ReaderRole::metadata: return ReadClass::metadata;
    default: return ReadClass::background;
    }
}

inline const char* read_class_name(ReadClass klass) {
    switch (klass) {
    case ReadClass::interactive: return "playback start/seek";
    case ReadClass::streaming: return "playback";
    case ReadClass::metadata: return "metadata";
    default: return "background";
    }
}

inline std::uint64_t class_read_ahead(ReadClass klass, std::uint64_t sequential_bytes) {
    switch (klass) {
    case ReadClass::streaming: return stored_read_ahead(sequential_bytes);
    case ReadClass::background: return std::min(stored_read_ahead(sequential_bytes), background_window);
    default: return 0;  // starts, seeks and metadata request exactly what they need
    }
}

class FetchGate {
public:
    using Ticket = std::uint64_t;

    Ticket enqueue(ReadClass klass) {
        std::lock_guard lock(mutex_);
        const auto ticket = next_++;
        waiting_.emplace(std::pair{static_cast<std::uint8_t>(klass), ticket}, ticket);
        return ticket;
    }

    // Becomes the holder when nothing is in flight and this is the best waiting ticket.
    bool try_begin(Ticket ticket) {
        std::lock_guard lock(mutex_);
        if (holder_ || waiting_.empty() || waiting_.begin()->second != ticket) return false;
        waiting_.erase(waiting_.begin());
        holder_ = ticket;
        return true;
    }

    void end(Ticket ticket) {
        {
            std::lock_guard lock(mutex_);
            if (holder_ == ticket) holder_.reset();
        }
        changed_.notify_all();
    }

    void cancel(Ticket ticket) {
        {
            std::lock_guard lock(mutex_);
            std::erase_if(waiting_, [ticket](const auto& item) { return item.second == ticket; });
        }
        changed_.notify_all();
    }

    // Blocks until `ticket` may start; `check` runs between short waits and may throw (abort),
    // in which case the ticket is withdrawn before the exception propagates.
    template <class Check>
    void wait(Ticket ticket, Check&& check) {
        while (!try_begin(ticket)) {
            try {
                check();
            } catch (...) {
                cancel(ticket);
                throw;
            }
            std::unique_lock lock(mutex_);
            changed_.wait_for(lock, std::chrono::milliseconds(25));
        }
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::map<std::pair<std::uint8_t, Ticket>, Ticket> waiting_;  // ordered by class, then arrival
    std::optional<Ticket> holder_;
    Ticket next_ = 1;
};

// Scoped holder of the gate for one request.
class FetchTurn {
public:
    template <class Check>
    FetchTurn(FetchGate& gate, ReadClass klass, Check&& check) : gate_(gate), ticket_(gate.enqueue(klass)) {
        gate_.wait(ticket_, std::forward<Check>(check));
    }
    ~FetchTurn() { gate_.end(ticket_); }
    FetchTurn(const FetchTurn&) = delete;
    FetchTurn& operator=(const FetchTurn&) = delete;

private:
    FetchGate& gate_;
    FetchGate::Ticket ticket_;
};

}  // namespace doujin
