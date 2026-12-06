#pragma once
// Failures the user sees name a kind; the full reason, masked, goes to a local log the message names.

#include <cctype>
#include <chrono>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include "units.hpp"

namespace doujin::failure {

inline constexpr std::string_view ellipsis = "\xe2\x80\xa6";

inline bool token_char(unsigned char ch) { return std::isalnum(ch) || ch == '_' || ch == '-'; }

inline bool url_end(char ch) {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '"' || ch == '\'' || ch == '<' ||
           ch == '>' || ch == ')' || ch == ']';
}

// URLs keep scheme and host; runs of 32+ token characters (keys, signatures) and cookie values are cut.
inline std::string mask(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    std::size_t i = 0;
    while (i < text.size()) {
        const auto rest = text.substr(i);
        const std::size_t scheme = rest.starts_with("https://") ? 8 : rest.starts_with("http://") ? 7 : 0;
        if (scheme) {
            std::size_t host_end = i + scheme;
            while (host_end < text.size() && !url_end(text[host_end]) && text[host_end] != '/' &&
                   text[host_end] != '?' && text[host_end] != '#')
                ++host_end;
            out.append(text.substr(i, host_end - i));
            std::size_t end = host_end;
            while (end < text.size() && !url_end(text[end])) ++end;
            if (end > host_end) {
                // A sentence's closing period or comma is not part of the URL.
                while (end > host_end + 1 && (text[end - 1] == '.' || text[end - 1] == ','))
                    --end;
                out.append("/").append(ellipsis);
            }
            i = end;
            continue;
        }
        bool cookie = false;
        for (const std::string_view name : {std::string_view("PHPSESSID="), std::string_view("Cookie: ")}) {
            if (!rest.starts_with(name)) continue;
            out.append(name).append(ellipsis);
            i += name.size();
            const bool whole_line = name.back() == ' ';
            while (i < text.size() && text[i] != '\n' && (whole_line || (text[i] != ';' && text[i] != ' '))) ++i;
            cookie = true;
            break;
        }
        if (cookie) continue;
        if (token_char(static_cast<unsigned char>(text[i])) &&
            (i == 0 || !token_char(static_cast<unsigned char>(text[i - 1])))) {
            std::size_t end = i;
            while (end < text.size() && token_char(static_cast<unsigned char>(text[end]))) ++end;
            if (end - i >= 32) {
                out.append(ellipsis);
                i = end;
                continue;
            }
            out.append(text.substr(i, end - i));
            i = end;
            continue;
        }
        out.push_back(text[i++]);
    }
    return out;
}

// The masked reason on one line for a message, at most `limit` bytes, cut at a character boundary.
inline std::string summary(std::string_view reason, std::size_t limit = 160) {
    auto text = mask(reason);
    for (auto& ch : text)
        if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
    while (!text.empty() && (text.back() == '.' || text.back() == ' ')) text.pop_back();
    if (text.size() <= limit) return text;
    auto cut = limit;
    while (cut > 0 && (static_cast<unsigned char>(text[cut]) & 0xC0) == 0x80) --cut;
    text.resize(cut);
    return text.append(ellipsis);
}

inline std::string lower(std::string_view text) {
    std::string out(text);
    for (auto& ch : out) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return out;
}

// A three-digit status after "HTTP ", "MediaFire " or "MEGA ", or 0.
inline int status_of(std::string_view text) {
    for (const std::string_view lead : {std::string_view("HTTP "), std::string_view("MediaFire "), std::string_view("MEGA ")}) {
        for (auto at = text.find(lead); at != std::string_view::npos; at = text.find(lead, at + 1)) {
            const auto digits = at + lead.size();
            if (digits + 3 > text.size()) continue;
            if (!std::isdigit(static_cast<unsigned char>(text[digits])) ||
                !std::isdigit(static_cast<unsigned char>(text[digits + 1])) ||
                !std::isdigit(static_cast<unsigned char>(text[digits + 2])))
                continue;
            if (digits + 3 < text.size() && std::isdigit(static_cast<unsigned char>(text[digits + 3]))) continue;
            return (text[digits] - '0') * 100 + (text[digits + 1] - '0') * 10 + (text[digits + 2] - '0');
        }
    }
    return 0;
}

inline std::string_view kind(std::string_view reason) {
    switch (status_of(reason)) {
    case 404: case 410: return "gone";
    case 401: return "access denied";
    case 403: return "blocked";
    case 429: return "rate limited";
    default: break;
    }
    if (const auto status = status_of(reason); status >= 500 && status < 600) return "connection";
    const auto text = lower(reason);
    const auto has = [&](std::string_view word) { return text.find(word) != std::string::npos; };
    if (has("cancel")) return "cancelled";
    for (const std::string_view word : {"winhttp", "timed out", "timeout", "connect", "resolve", "tls", "certificate",
                                        "reset", "network"})
        if (has(word)) return "connection";
    if (has("no audio") || has("no playable")) return "no audio";
    for (const std::string_view word : {"ZIP", "RAR", "DEFLATE", "CRC", "FLAC", "MP3", "Ogg", "CUE"})
        if (reason.find(word) != std::string_view::npos) return "format";
    if (has("inflate") || has("central directory")) return "format";
    return "unexpected";
}

inline std::string utc_now() {
    const auto now = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm parts{};
#ifdef _WIN32
    gmtime_s(&parts, &now);
#else
    gmtime_r(&now, &parts);
#endif
    char text[32]{};
    std::strftime(text, sizeof text, "%Y-%m-%dT%H:%M:%SZ", &parts);
    return text;
}

// Appends "<UTC time>\t<job>\t<kind>\t<masked reason>"; past the limit the log moves to <name>.1 first.
// Returns the kind. Never throws: a log that cannot be written still leaves the kind for the message.
inline std::string_view record(const std::filesystem::path& log, std::string_view job, std::string_view reason,
                               std::uintmax_t limit = doujin::mib(1)) {
    const auto found = kind(reason);
    try {
        auto masked = mask(reason);
        for (auto& ch : masked)
            if (ch == '\n' || ch == '\r' || ch == '\t') ch = ' ';
        const auto line = utc_now() + "\t" + std::string(job) + "\t" + std::string(found) + "\t" + masked + "\n";
        std::uintmax_t size = 0;
        if (std::ifstream existing(log, std::ios::binary | std::ios::ate); existing) {
            const auto end = existing.tellg();
            if (end > 0) size = static_cast<std::uintmax_t>(end);
        }
        if (size && size + line.size() > limit) {
            auto older = log;
            older += ".1";
            std::error_code error;
            std::filesystem::rename(log, older, error);
        }
        std::ofstream out(log, std::ios::binary | std::ios::app);
        out << line;
    } catch (...) {
    }
    return found;
}

}  // namespace doujin::failure
