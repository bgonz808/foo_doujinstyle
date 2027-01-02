#pragma once
// Why a release has no tracks, from what the catalog holds for it: something that may yet work is tried again;
// something that cannot is gone.
#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace doujin::entry_outcome {

// `unpack`: its archive is of a format only foobar2000's archive unpacker reads, and has not been listed yet.
enum class Kind { ready, retry, gone, unpack };

struct Outcome {
    Kind kind = Kind::retry;
    std::string reason;
    std::string format = {}, address = {};  // for `unpack`: the archive's format and its link
};

inline constexpr char mark = '\x1f';

// The worker's line for a release that ended without tracks.
inline std::string line(std::int64_t release, const Outcome& outcome) {
    std::string reason;
    for (const char ch : outcome.reason.substr(0, 300))
        if (static_cast<unsigned char>(ch) >= 0x20) reason += ch;
        else if (!reason.empty() && reason.back() != ' ') reason += ' ';
    while (!reason.empty() && reason.back() == ' ') reason.pop_back();
    auto text = std::string(1, mark) + std::to_string(release) + "\t" +
                (outcome.kind == Kind::gone ? "gone" : outcome.kind == Kind::unpack ? "unpack" : "retry") + "\t" + reason;
    if (outcome.kind == Kind::unpack) text += "\t" + outcome.format + "\t" + outcome.address;
    return text;
}

inline std::optional<std::pair<std::int64_t, Outcome>> read(std::string_view text) {
    if (text.empty() || text.front() != mark) return {};
    text.remove_prefix(1);
    const auto first = text.find('\t');
    const auto second = first == text.npos ? text.npos : text.find('\t', first + 1);
    if (second == text.npos) return {};
    std::int64_t release = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + first, release);
    if (error != std::errc{} || end != text.data() + first || release <= 0) return {};
    const auto kind = text.substr(first + 1, second - first - 1);
    const auto rest = text.substr(second + 1);
    if (kind == "unpack") {
        // After the reason: the archive's format, then its link.
        const auto format_at = rest.find('\t');
        const auto address_at = format_at == rest.npos ? rest.npos : rest.find('\t', format_at + 1);
        if (address_at == rest.npos) return {};
        Outcome outcome{Kind::unpack, std::string(rest.substr(0, format_at)),
                        std::string(rest.substr(format_at + 1, address_at - format_at - 1)), std::string(rest.substr(address_at + 1))};
        if (outcome.format.empty() || (!outcome.address.starts_with("https://") && !outcome.address.starts_with("http://"))) return {};
        return std::pair{release, std::move(outcome)};
    }
    if (kind != "gone" && kind != "retry") return {};
    return std::pair{release, Outcome{kind == "gone" ? Kind::gone : Kind::retry, std::string(rest)}};
}

}  // namespace doujin::entry_outcome
