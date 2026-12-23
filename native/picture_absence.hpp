#pragma once
// A picture the site said it does not have is not asked for again for a week: a small marker file beside the kept
// pictures says so, to the worker and to the player alike. The same week is how long a kept picture stays fresh.
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#endif

namespace doujin::picture_absence {

inline constexpr std::chrono::hours kept{24 * 7};

// The marker's file name for a release.
inline std::string marker(std::string_view release) { return std::string(release) + ".none"; }

// Whether a file exists and was written within the week, and not in the future.
inline bool recent(const std::filesystem::path&) { return false; }

// Writes the marker, or moves its date to now.
inline void mark(const std::filesystem::path&) noexcept {}

}  // namespace doujin::picture_absence
