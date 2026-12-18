#pragma once
// A network request that a stop request can end while a call on it is blocked.
#include <atomic>
#include <stop_token>
#include <utility>

namespace doujin {

// Owns closing a request: on a stop request or when the owner is done, whichever comes first, exactly once.
// Closing a request from another thread is how a blocked call on it is made to return.
template <class Close>
class RequestCancel {
public:
    RequestCancel(std::stop_token stop, Close close) : close_(std::move(close)), on_stop_(std::move(stop), Fire{this}) {}
    ~RequestCancel() { close_once(); }
    RequestCancel(const RequestCancel&) = delete;
    RequestCancel& operator=(const RequestCancel&) = delete;

    // True once a stop request closed the request: a failed call on it was cancelled, not refused by the network.
    bool stopped() const noexcept { return stopped_.load(); }

private:
    void close_once() noexcept {
        if (!closed_.exchange(true)) close_();
    }
    struct Fire {
        RequestCancel* self;
        void operator()() const noexcept {
            self->stopped_.store(true);
            self->close_once();
        }
    };

    Close close_;
    std::atomic<bool> closed_{false}, stopped_{false};
    std::stop_callback<Fire> on_stop_;  // last: it may fire as it is made, and is gone before anything it uses
};

namespace detail {
inline thread_local const std::stop_token* request_stop_here = nullptr;
}

// The stop that applies to requests made on this thread; one that can never fire outside a job.
inline std::stop_token request_stop() noexcept {
    return detail::request_stop_here ? *detail::request_stop_here : std::stop_token{};
}

// For the span of a job on this thread, its requests end when `stop` is requested.
class RequestStopScope {
public:
    explicit RequestStopScope(std::stop_token stop) : stop_(std::move(stop)), previous_(detail::request_stop_here) {
        detail::request_stop_here = &stop_;
    }
    ~RequestStopScope() { detail::request_stop_here = previous_; }
    RequestStopScope(const RequestStopScope&) = delete;
    RequestStopScope& operator=(const RequestStopScope&) = delete;

private:
    std::stop_token stop_;
    const std::stop_token* previous_;
};

// One stop for everything a worker process is doing.
inline std::stop_source& worker_stop() {
    static std::stop_source source;
    return source;
}

}  // namespace doujin
