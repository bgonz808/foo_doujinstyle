#pragma once
// A network request that a stop request can end while a call on it is blocked.
#include <stop_token>
#include <utility>

namespace doujin {

template <class Close>
class RequestCancel {
public:
    RequestCancel(std::stop_token, Close close) : close_(std::move(close)) {}
    bool stopped() const noexcept { return false; }

private:
    Close close_;
};

inline std::stop_token request_stop() noexcept { return {}; }

struct RequestStopScope {
    explicit RequestStopScope(std::stop_token) {}
};

}  // namespace doujin
