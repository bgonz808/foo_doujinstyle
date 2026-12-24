#include "archive_inspection.hpp"
#include <zlib.h>
#include <cassert>
#include <iostream>
#include <fstream>
#include <iterator>
#include "units.hpp"

int main(int argc, char** argv) {
    using doujin::archive_inspection::filename_from_disposition;
    using doujin::archive_inspection::catalog_number;
    assert(filename_from_disposition("attachment; filename=\"[NBCD-025] Release.zip\"") == "[NBCD-025] Release.zip");
    assert(filename_from_disposition("attachment; filename*=UTF-8''%5BNBCD-025%5D%20Release.zip") == "[NBCD-025] Release.zip");
    assert(filename_from_disposition("attachment; filename=\"../evil.zip\"").empty());
    assert(filename_from_disposition("attachment; filename*=UTF-8''%ZZ").empty());
    assert(filename_from_disposition("attachment; filename=\"line\rbreak.zip\"").empty());
    assert(catalog_number("［ＮＢＣＤ－０２５］ Album", true) == "NBCD-025");
    assert(catalog_number("[NBCD-025] Album", true) == "NBCD-025");
    assert(catalog_number("X [NBCD-025] Album", true).empty());
    {
        // A download that is one audio file is a container of one member, the file itself: it is listed, counted
        // and its start read like an archive's member, so that it is published and played the same way.
        std::string flac("fLaC");
        flac += std::string("\x80\x00\x00\x22", 4) + std::string("\x10\x00\x10\x00", 4) + std::string(6, '\0') +
                std::string("\x0a\xc4\x42\xf0\x00\x0a\xc4\x40", 8) + std::string(16, '\0');
        flac.resize(70000, 'x');
        const doujin::DeflateApi api{&inflateInit2_, &inflate, &inflateEnd, &crc32};
        const auto serve = [&](std::optional<std::uint64_t> start, std::size_t length, const std::string&) {
            const auto at = start.value_or(flac.size() - std::min(flac.size(), length));
            const auto count = std::min(length, flac.size() - static_cast<std::size_t>(at));
            return doujin::CatalogRangeReply{{at, at + count - 1, flac.size()}, flac.substr(static_cast<std::size_t>(at), count), "", {}, ""};
        };
        doujin::CatalogZipRange one(serve, api, units::mebi{2}, 64);
        assert(!one.open(65557));
        const auto report = doujin::archive_inspection::head_probe(one, "folder/01 Song.flac", {true, true, 12, units::kibi{96}});
        assert(report.at("format") == "file" && report.at("archive_bytes") == 70000);
        assert(report.at("audio_members") == 1 && report.at("inventory").size() == 1);
        const auto& member = report.at("inventory").at(0);
        assert(member.at("path") == "01 Song.flac" && member.at("kind") == "audio_candidate");
        assert(member.at("zip_method") == 0 && member.at("zip_header_offset") == 0);
        assert(member.at("uncompressed_bytes") == 70000 && member.at("compressed_bytes") == 70000);
        assert(report.at("audio_probes").contains("01 Song.flac") && report.at("header_probe_pass_complete") == true);
        // What it cost to read is reported as for any archive: the catalog refuses a report without it.
        assert(report.at("archive_http").at("body_bytes").is_number() && report.at("archive_http").at("body_bytes") > 0);
        assert(doujin::content::publishable_catalog_format("file") && doujin::content::audio(doujin::content::Kind::flac) &&
               doujin::content::audio(doujin::content::Kind::tta) && !doujin::content::audio(doujin::content::Kind::zip) &&
               !doujin::content::audio(doujin::content::Kind::unknown));
        // Something that is neither an archive nor audio stays unknown, with nothing listed.
        std::string other(5000, 'q');
        const auto dull = [&](std::optional<std::uint64_t> start, std::size_t length, const std::string&) {
            const auto at = start.value_or(other.size() - std::min(other.size(), length));
            const auto count = std::min(length, other.size() - static_cast<std::size_t>(at));
            return doujin::CatalogRangeReply{{at, at + count - 1, other.size()}, other.substr(static_cast<std::size_t>(at), count), "", {}, ""};
        };
        doujin::CatalogZipRange plain(dull, api, units::mebi{2}, 64);
        assert(!plain.open(65557));
        const auto nothing = doujin::archive_inspection::head_probe(plain, "notes.bin", {true, true, 12, units::kibi{96}});
        assert(nothing.at("format") == "unknown" && !nothing.contains("inventory"));
    }
    if (argc != 2) return 1;
    std::ifstream stream(argv[1], std::ios::binary);
    const std::string contents((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
    const doujin::DeflateApi z{&inflateInit2_, &inflate, &inflateEnd, &crc32};
    auto fetch = [&](std::optional<std::uint64_t> start, std::size_t length, const std::string& validator) {
        assert(validator.empty() || validator == "\"revision1\"");
        const auto at = start.value_or(contents.size() - std::min(contents.size(), length));
        const auto count = std::min(length, contents.size() - static_cast<std::size_t>(at));
        return doujin::CatalogRangeReply{{at, at + count - 1, contents.size()},
            contents.substr(static_cast<std::size_t>(at), count), "\"revision1\"", {}, ""};
    };
    doujin::CatalogZipRange reader(fetch, z, units::mebi{2}, 64);
    if (!reader.open(65557)) {
        std::cout << doujin::archive_inspection::head_probe(reader, argv[1], {true, true, 12, units::kibi{96}}).dump() << '\n';
    } else {
        const auto result = doujin::archive_inspection::inspect(reader, {true, true, 12, units::kibi{96}});
        std::cout << result.dump() << '\n';
    }
}
