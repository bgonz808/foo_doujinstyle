#pragma once
// A picture the site said it does not have is not asked for again for a while (a week unless set otherwise): a
// small marker file beside the kept pictures says so, to the worker and to the player alike. The same while is how
// long a kept picture stays fresh.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#endif

namespace doujin::picture_absence {

inline constexpr std::chrono::hours kept{24 * 7};

// The marker's file name for a release.
inline std::string marker(std::string_view release) { return std::string(release) + ".none"; }

// How long, from a number of days as set by the listener; at least a day, at most a year.
inline std::chrono::hours days(std::int64_t count) {
    return std::chrono::hours(24 * (count < 1 ? 1 : count > 365 ? 365 : count));
}

// Whether a file exists and was written within `within` of now, and not in the future. A marker holds the date the
// site answered, never a date to ask again, so a changed setting applies to what is already kept.
inline bool recent(const std::filesystem::path& file, std::chrono::hours within = kept) {
#ifdef _WIN32
    // Win32 timestamp directly; MSVC STL last_write_time combines flag enumerators that Clang's
    // EnumCastOutOfRange rejects.
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return false;
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const auto ticks = [](FILETIME t) -> std::uint64_t {
        return (static_cast<std::uint64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime;
    };
    const auto modified = ticks(data.ftLastWriteTime), current = ticks(now);
    return modified <= current &&
           current - modified < static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(within).count()) * 10000000;
#else
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) return false;
    const auto written = std::filesystem::last_write_time(file, error);
    if (error) return false;
    const auto age = std::filesystem::file_time_type::clock::now() - written;
    return age >= decltype(age)::zero() && age < within;
#endif
}

// When a file was last written, in seconds since 1970; nothing for no such file.
inline std::optional<std::int64_t> written(const std::filesystem::path& file) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &data) || (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return std::nullopt;
    const auto ticks = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    return static_cast<std::int64_t>(ticks / 10000000) - 11644473600LL;  // 1601 to 1970
#else
    std::error_code error;
    if (!std::filesystem::is_regular_file(file, error)) return std::nullopt;
    const auto at = std::filesystem::last_write_time(file, error);
    if (error) return std::nullopt;
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::clock_cast<std::chrono::system_clock>(at).time_since_epoch()).count();
#endif
}

// Writes the marker, or moves its date to now.
inline void mark(const std::filesystem::path& file) noexcept {
    try {
        std::ofstream(file, std::ios::binary | std::ios::trunc) << '-';
    } catch (...) {
    }
}

}  // namespace doujin::picture_absence
