#include "archive_inspection.hpp"

#include <zlib.h>

#include <cassert>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "units.hpp"

namespace {
void put(std::string& out, std::uint32_t value, int bytes) {
    for (int i = 0; i < bytes; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xff));
}

// A ZIP of stored members, large enough that its members lie outside the tail read when it is opened.
std::string archive(const std::vector<std::string>& names) {
    std::string out, directory;
    for (std::size_t i = 0; i < names.size(); ++i) {
        const std::string data(200000, static_cast<char>('A' + i));
        const auto crc = static_cast<std::uint32_t>(crc32(0, reinterpret_cast<const Bytef*>(data.data()), static_cast<uInt>(data.size())));
        const auto at = static_cast<std::uint32_t>(out.size());
        const auto size = static_cast<std::uint32_t>(data.size()), name = static_cast<std::uint32_t>(names[i].size());
        put(out, 0x04034b50, 4); put(out, 20, 2); put(out, 0, 2); put(out, 0, 2); put(out, 0, 4);
        put(out, crc, 4); put(out, size, 4); put(out, size, 4); put(out, name, 2); put(out, 0, 2);
        out += names[i] + data;
        put(directory, 0x02014b50, 4); put(directory, 20, 2); put(directory, 20, 2); put(directory, 0, 2); put(directory, 0, 2);
        put(directory, 0, 4); put(directory, crc, 4); put(directory, size, 4); put(directory, size, 4);
        put(directory, name, 2); put(directory, 0, 2); put(directory, 0, 2); put(directory, 0, 2); put(directory, 0, 2);
        put(directory, 0, 4); put(directory, at, 4);
        directory += names[i];
    }
    const auto start = static_cast<std::uint32_t>(out.size()), count = static_cast<std::uint32_t>(names.size());
    out += directory;
    put(out, 0x06054b50, 4); put(out, 0, 2); put(out, 0, 2); put(out, count, 2); put(out, count, 2);
    put(out, static_cast<std::uint32_t>(directory.size()), 4); put(out, start, 4); put(out, 0, 2);
    return out;
}
}  // namespace

int main() {
    using doujin::archive_inspection::inspect;
    using doujin::archive_inspection::Progress;
    const std::vector<std::string> names{"01.mp3", "02.mp3", "03.mp3", "04.mp3", "05.mp3", "06.mp3"};
    const auto contents = archive(names);
    const doujin::DeflateApi z{&inflateInit2_, &inflate, &inflateEnd, &crc32};
    int fetches = 0;
    const auto fetch = [&](std::optional<std::uint64_t> start, std::size_t length, const std::string&) {
        ++fetches;
        const auto at = start.value_or(contents.size() - std::min(contents.size(), length));
        const auto count = std::min(length, contents.size() - static_cast<std::size_t>(at));
        return doujin::CatalogRangeReply{{at, at + count - 1, contents.size()},
            contents.substr(static_cast<std::size_t>(at), count), "\"one\"", {}, ""};
    };
    const doujin::archive_inspection::Options options{true, false, 12, units::kibi{96}};

    // Left alone: every track's header is read.
    doujin::CatalogZipRange whole(fetch, z, units::mebi{2}, 64);
    assert(whole.open(65557));
    const int opening = fetches;
    const auto complete = inspect(whole, options);
    const int whole_pass = fetches - opening;
    assert(complete.at("audio_probes").size() == names.size() && whole_pass >= static_cast<int>(names.size()));

    // Asked to stop after three tracks: it stops there, and those three were handed over as they were read.
    auto kept = nlohmann::ordered_json::object();
    std::stop_source source;
    Progress interrupted;
    interrupted.stop = source.get_token();
    interrupted.learned = [&](const std::string& name, const nlohmann::ordered_json& probe) {
        kept[name] = probe;
        if (kept.size() == 3) source.request_stop();
    };
    doujin::CatalogZipRange first(fetch, z, units::mebi{2}, 64);
    assert(first.open(65557));
    bool stopped = false;
    try {
        (void)inspect(first, options, interrupted);
    } catch (const doujin::archive_inspection::Stopped&) {
        stopped = true;
    }
    assert(stopped && kept.size() == 3 && kept.contains("01.mp3") && kept.contains("03.mp3"));

    // Taken up again with what was kept: only the other three are read, and the result is the same as left alone.
    std::vector<std::string> read_now;
    Progress resumed;
    resumed.known = &kept;
    resumed.learned = [&](const std::string& name, const nlohmann::ordered_json&) { read_now.push_back(name); };
    doujin::CatalogZipRange second(fetch, z, units::mebi{2}, 64);
    assert(second.open(65557));
    const int before = fetches;
    const auto finished = inspect(second, options, resumed);
    assert((read_now == std::vector<std::string>{"04.mp3", "05.mp3", "06.mp3"}));
    assert(fetches - before < whole_pass);
    assert(finished.at("audio_probes") == complete.at("audio_probes"));
    assert(finished.at("header_probe_pass_complete") == complete.at("header_probe_pass_complete"));

    // A header that could not be read is not handed over as read, so the next pass reads it.
    {
        bool failing = true;
        const auto flaky = [&](std::optional<std::uint64_t> start, std::size_t length, const std::string& validator) {
            // The fourth track lies between 600 kB and 800 kB.
            if (failing && start && *start >= 600000 && *start < 800000) throw std::runtime_error("connection lost");
            return fetch(start, length, validator);
        };
        auto read = nlohmann::ordered_json::object();
        Progress partial;
        partial.learned = [&](const std::string& name, const nlohmann::ordered_json& probe) { read[name] = probe; };
        doujin::CatalogZipRange third(flaky, z, units::mebi{2}, 64);
        assert(third.open(65557));
        const auto patchy = inspect(third, options, partial);
        assert(read.size() == 5 && !read.contains("04.mp3"));
        assert(patchy.at("audio_probes").at("04.mp3").at("prefix_status") == "connection lost");
        assert(patchy.at("header_probe_pass_complete") == false);

        failing = false;
        std::vector<std::string> retried;
        Progress again;
        again.known = &read;
        again.learned = [&](const std::string& name, const nlohmann::ordered_json&) { retried.push_back(name); };
        doujin::CatalogZipRange fourth(flaky, z, units::mebi{2}, 64);
        assert(fourth.open(65557));
        const auto mended = inspect(fourth, options, again);
        assert((retried == std::vector<std::string>{"04.mp3"}));
        assert(mended.at("audio_probes") == complete.at("audio_probes"));
    }
}
