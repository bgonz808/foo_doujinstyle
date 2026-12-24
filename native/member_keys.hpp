#pragma once
// What a host needs to read a file besides its address (a MEGA folder file's key), kept by address while the player
// runs. A track file holds it; the address the transport is given does not.
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>

namespace doujin::member_keys {

inline constexpr std::size_t limit = 8192;  // addresses kept; beyond it the oldest knowledge is dropped at once

namespace detail {
inline std::mutex& lock() {
    static std::mutex value;
    return value;
}
inline std::unordered_map<std::string, std::string>& kept() {
    static std::unordered_map<std::string, std::string> value;
    return value;
}
}  // namespace detail

inline void keep(std::string_view address, std::string_view key) {
    if (address.empty() || key.empty()) return;
    const std::lock_guard guard(detail::lock());
    auto& kept = detail::kept();
    if (kept.size() >= limit && !kept.contains(std::string(address))) kept.clear();
    kept.insert_or_assign(std::string(address), std::string(key));
}

// Empty when nothing is kept for the address.
inline std::string of(std::string_view address) {
    const std::lock_guard guard(detail::lock());
    const auto found = detail::kept().find(std::string(address));
    return found == detail::kept().end() ? std::string() : found->second;
}

}  // namespace doujin::member_keys
