#include "failure_report.hpp"
#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace fs = std::filesystem;

static std::string read_all(const fs::path& path) {
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

int main() {
    using doujin::failure::kind;
    using doujin::failure::mask;
    using doujin::failure::record;
    // What the user sees: a kind of failure. The full reason goes to the log.
    assert(kind("MediaFire archive download returned HTTP 404") == "gone");
    assert(kind("DoujinStyle release returned HTTP 410") == "gone");
    assert(kind("MediaFire 403; no distinct replacement offer was found") == "blocked");
    assert(kind("MediaFire archive link resolution failed: HTTP 429") == "rate limited");
    assert(kind("MEGA storage range returned HTTP 401") == "access denied");
    assert(kind("DoujinStyle catalog returned HTTP 503") == "connection");
    assert(kind("WinHTTP request failed (12002): the operation timed out") == "connection");
    assert(kind("Archive job cancelled") == "cancelled");
    assert(kind("ZIP central directory is truncated") == "format");
    assert(kind("Release has no audio members") == "no audio");
    assert(kind("connection reset while reading https://x.example/a.zip") == "connection");
    assert(kind("Malformed archive response") == "unexpected");

    // Secrets never reach the log: URLs keep scheme and host; keys, signatures and cookies are cut.
    assert(mask("GET https://download1234.mediafire.com/a1b2c3/zz9/file.zip failed") ==
           "GET https://download1234.mediafire.com/\xe2\x80\xa6 failed");
    assert(mask("https://mega.nz/file/AbCdEfGh#0123456789abcdefghijABCDEFGHIJ0123456789") ==
           "https://mega.nz/\xe2\x80\xa6");
    assert(mask("see (https://doujinstyle.com/?p=page&type=1&id=27624).") == "see (https://doujinstyle.com/\xe2\x80\xa6).");
    assert(mask("key 0123456789abcdef0123456789abcdef0123 rejected") == "key \xe2\x80\xa6 rejected");
    assert(mask("PHPSESSID=abc123; path=/") == "PHPSESSID=\xe2\x80\xa6; path=/");
    assert(mask("Cookie: a=1; b=2") == "Cookie: \xe2\x80\xa6");
    assert(mask("Release 27624 has no audio") == "Release 27624 has no audio");
    assert(mask("https://doujinstyle.com") == "https://doujinstyle.com");

    // The message shows the masked reason on one line, cut at a character boundary.
    using doujin::failure::summary;
    assert(summary("Release is missing from this catalog; search first.") ==
           "Release is missing from this catalog; search first");
    assert(summary("HTTP 429\nat\thttps://x.example/signed/token") == "HTTP 429 at https://x.example/\xe2\x80\xa6");
    assert(summary("\xe5\xb7\xa1\xe3\x82\x8b", 4) == "\xe5\xb7\xa1\xe2\x80\xa6");

    // The log: one masked line per failure; past the limit it rotates to <name>.1.
    const auto dir = fs::temp_directory_path() /
        ("doujin-failure-report-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const auto log = dir / "worker.log";
    assert(record(log, "search", "MediaFire archive download returned HTTP 404 for https://download9.mediafire.com/tok/x.zip") ==
           "gone");
    const auto first = read_all(log);
    assert(first.find("\tsearch\tgone\t") != std::string::npos);
    assert(first.find("https://download9.mediafire.com/\xe2\x80\xa6") != std::string::npos);
    assert(first.find("tok") == std::string::npos && first.back() == '\n');
    (void)record(log, "archive", std::string(200, '.') + " Archive job cancelled", 256);
    assert(fs::exists(dir / "worker.log.1") && read_all(dir / "worker.log.1") == first);
    assert(read_all(log).find("\tarchive\tcancelled\t") != std::string::npos);
    fs::remove_all(dir);
}
