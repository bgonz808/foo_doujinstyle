#include "zip_inventory.hpp"
#include <cassert>
#include <iostream>

int main() {
    auto member = [](std::string name, std::uint64_t size, unsigned flags = 0) {
        return nlohmann::ordered_json{{"filename", std::move(name)}, {"compress_size", size / 2},
            {"file_size", size}, {"CRC", 0xdeadbeef}, {"header_offset", 10},
            {"compress_type", 8}, {"flag_bits", flags}};
    };
    auto archive = nlohmann::ordered_json::array({member("Album/", 0), member("Album/01.FLAC", 64000),
        member("Album/cover.JPG", 1024), member("__MACOSX/._01.flac", 5),
        member("Album/README.txt", 52), member("Album/.hidden", 11),
        member("Album/sub/sound.MP3", 1024, 1)});
    const auto report = doujin::zip_inventory::project(archive);
    assert(report["members"] == 6);
    assert(report["audio_members"] == 2);
    assert(report["playable_indices"] == nlohmann::ordered_json::array({1, 6}));
    assert(report["entry_indices"] == nlohmann::ordered_json::array({1, 2, 3, 4, 5, 6}));
    assert(report["sidecar_candidates"] == nlohmann::ordered_json::array({4}));
    assert(report["roots"] == nlohmann::ordered_json::array({"Album", "__MACOSX"}));
    assert(report["member_types"]["archive_metadata"] == 1);
    assert(report["member_types"]["artwork"] == 1);
    assert(report["unknown_suffixes"]["(none)"] == 1);
    assert(report["inventory"][0]["crc32"] == "deadbeef");
    assert(report["inventory"][5]["encrypted"] == true);
    assert(report["artwork"].size() == 1);
    for (const auto& bad : {nlohmann::ordered_json::object(), nlohmann::ordered_json(nullptr)}) {
        try { (void)doujin::zip_inventory::project(bad); assert(false); }
        catch (const std::runtime_error&) { }
    }
    {
        // An unflagged UTF-8 name decodes to its own bytes. Its raw spelling is still recorded: the
        // reference's identity was first published from the CP437 reading of those bytes.
        auto utf8 = member("Album/\xe5\xb7\xa1.m4a", 1000);
        utf8["raw_name"] = "416c62756d2fe5b7a12e6d3461";
        utf8["encoding"] = "utf-8-inferred";
        const auto named = doujin::zip_inventory::project(nlohmann::ordered_json::array({utf8}));
        assert(named["inventory"][0]["zip_name"]["raw"] == "416c62756d2fe5b7a12e6d3461");
        assert(named["inventory"][0]["zip_name"]["encoding"] == "utf-8-inferred");
    }
    auto invalid = nlohmann::ordered_json::array({member(std::string(5000, 'A'), 1)});
    try { (void)doujin::zip_inventory::project(invalid); assert(false); }
    catch (const std::runtime_error&) { }
    std::cout << "ZIP inventory native fixture: PASS\n";
}
