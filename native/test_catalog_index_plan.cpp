#include "catalog_index_plan.hpp"
#include "catalog_idle_plan.hpp"
#include <set>
#include <cassert>
#include <chrono>
#include <stdexcept>
#include <string>

int main() {
    {
        // Idle reads a directory again when its names were decoded by older rules or show mojibake.
        using doujin::idle_plan::stale_names;
        const nlohmann::json stale = {{"inventory", {{{"path", "\xcf\x83\xe2\x95\x96\xc3\xad.m4a"},
            {"zip_name", {{"raw", "e5b7a12e6d3461"}, {"encoding", "cp437"}}}}}}};
        const nlohmann::json healed = {{"inventory", {{{"path", "\xe5\xb7\xa1.m4a"},
            {"zip_name", {{"raw", "e5b7a12e6d3461"}, {"encoding", "utf-8-inferred"}}}}}}};
        const nlohmann::json garbled = {{"inventory", {{{"path", "Caf\xc3\x83\xc2\xa9.mp3"}}}}};
        const nlohmann::json broken = {{"inventory", {{{"path", "a.mp3"}, {"zip_name", {{"raw", "zz"}, {"encoding", "cp437"}}}}}}};
        assert(stale_names(stale) && !stale_names(healed) && stale_names(garbled) && !stale_names(broken));
        assert(!stale_names(nlohmann::json::object()));
    }
    const auto db = doujin::connect(":memory:", SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE);
    auto exec = [&](const std::string& sql) {
        char* error = nullptr;
        if (sqlite3_exec(db.get(), sql.c_str(), nullptr, nullptr, &error) != SQLITE_OK) {
            const std::string message(error ? error : "SQL error");
            sqlite3_free(error);
            throw std::runtime_error(message);
        }
    };
    exec("CREATE TABLE releases (id INTEGER PRIMARY KEY,offer_checked INTEGER,offer_error TEXT);"
         "CREATE TABLE copies (id INTEGER PRIMARY KEY,share_url TEXT,host TEXT,offer TEXT,"
         "archive_checked INTEGER,archive_error TEXT,archive TEXT);"
         "CREATE TABLE release_copies (release_id INTEGER,copy_id INTEGER,current INTEGER);"
         "INSERT INTO releases VALUES(1,NULL,NULL),(2,990000,NULL),(3,0,'timeout'),(4,999999,NULL),(5,999999,NULL),(6,999999,NULL),(7,999999,NULL),"
         // Looked up long ago, successfully: 8's link still gives an archive that reads; 9's archive failed; 30 has no copy.
         "(8,0,NULL),(9,0,NULL),(30,0,NULL);"
         "INSERT INTO copies VALUES"
         "(10,'https://www.mediafire.com/file/abc/Test/file','mediafire.com','{}',NULL,NULL,NULL),"
         "(11,'https://mega.nz/file/PublicID#AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8','mega.nz','{}',NULL,NULL,NULL),"
         "(12,'https://mediafire.com.evil.org/file/abc','mediafire.com','{}',NULL,NULL,NULL),"
         "(13,'https://www.mediafire.com/file/def/Test/file','mediafire.com','not-json',NULL,NULL,NULL),"
         "(14,'https://www.mediafire.com/file/ghi/Test/file','mediafire.com','{}',10,NULL,'not-json'),"
         "(15,'https://www.mediafire.com/file/jkl/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"zip\",\"audio_probes\":{},\"header_probe_pass_complete\":true,\"inventory\":[]}'),"
         // A RAR indexed before member inventories existed must be re-probed; 7z has no member support.
         "(16,'https://www.mediafire.com/file/mno/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"rar\"}'),"
         "(17,'https://www.mediafire.com/file/pqr/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"7z\",\"readers\":" + std::to_string(doujin::content::reader_set) + "}'),"
         "(18,'https://www.mediafire.com/file/stu/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"rar\",\"audio_probes\":{},\"header_probe_pass_complete\":true,\"inventory\":[]}'),"
         // Indexed before CUE support: a CUE member without an indexed sheet is re-probed once.
         "(19,'https://www.mediafire.com/file/vwx/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"zip\",\"audio_probes\":{},\"header_probe_pass_complete\":true,\"inventory\":[{\"path\":\"a/disc.cue\",\"suffix\":\".cue\",\"kind\":\"metadata\"},{\"path\":\"a/Disc.flac\",\"suffix\":\".flac\",\"kind\":\"audio_candidate\"}]}'),"
         // Track-per-file layout (sheet stem matches no audio member): nothing to split, no re-probe.
         // An attempted but incomplete header pass waits for the retry TTL (no re-probe on every search);
         // never-attempted passes and new members still re-probe immediately.
         "(22,'https://www.mediafire.com/file/efg/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"zip\",\"audio_probes\":{\"a.flac\":{\"prefix_status\":\"timeout\"}},\"header_probe_pass_complete\":false,\"inventory\":[{\"path\":\"a.flac\",\"suffix\":\".flac\",\"kind\":\"audio_candidate\",\"zip_method\":0}]}'),"
         "(23,'https://www.mediafire.com/file/hij/Test/file','mediafire.com','{}',900000,NULL,'{\"format\":\"zip\",\"audio_probes\":{\"a.flac\":{\"prefix_status\":\"timeout\"}},\"header_probe_pass_complete\":false,\"inventory\":[{\"path\":\"a.flac\",\"suffix\":\".flac\",\"kind\":\"audio_candidate\",\"zip_method\":0}]}'),"
         "(21,'https://www.mediafire.com/file/bcd/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"zip\",\"audio_probes\":{},\"header_probe_pass_complete\":true,\"inventory\":[{\"path\":\"00 album.cue\",\"suffix\":\".cue\",\"kind\":\"metadata\"},{\"path\":\"Disc A/01.flac\",\"suffix\":\".flac\",\"kind\":\"audio_candidate\"}]}'),"
         "(20,'https://www.mediafire.com/file/yza/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"zip\",\"audio_probes\":{},\"header_probe_pass_complete\":true,\"inventory\":[{\"path\":\"a/disc.cue\",\"suffix\":\".cue\",\"kind\":\"metadata\"}],\"cue_sheets\":{\"a/disc.cue\":{\"status\":\"malformed\"}}}');"
         // Nothing to publish was found: by this build's readers (25), by an earlier build's (26), by a build that kept no number (27).
         "INSERT INTO copies VALUES(25,'https://www.mediafire.com/file/r25/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"unknown\",\"readers\":" + std::to_string(doujin::content::reader_set) + "}'),"
         "(26,'https://www.mediafire.com/file/r26/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"7z\",\"readers\":1}'),"
         "(27,'https://www.mediafire.com/file/r27/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"unknown\"}');"
         "INSERT INTO releases VALUES(31,999999,NULL);"
         "INSERT INTO release_copies VALUES(31,25,1),(31,26,1),(31,27,1);"
         "INSERT INTO copies VALUES(24,'https://www.mediafire.com/file/klm/Test/file','mediafire.com','{}',999999,'HTTP 404',NULL);"
         "INSERT INTO release_copies VALUES(8,15,1),(9,24,1),(9,15,0),(1,10,1),(1,11,1),(1,12,1),(1,13,1),"
         "(2,14,1),(2,15,1),(3,10,0),(4,10,0),(5,16,1),(5,17,1),(5,18,1),(6,19,1),(6,20,1),(6,21,1),(7,22,1),(7,23,1);");
    using doujin::index_plan::select;
    auto plan = select(db.get(), nlohmann::json::array({1,2,3,4}), 1000000, true);
    assert((plan["offers"] == nlohmann::json::array({1,3}))); // 2/4 still fresh
    assert(plan["archives"].size() == 3); // current only; unsafe URLs and JSON excluded
    assert(plan["archives"][0]["id"] == 11);
    assert(plan["archives"][1]["id"] == 10);
    assert(plan["archives"][2]["id"] == 14); // corrupted stored archive gets re-probed
    assert(select(db.get(), nlohmann::json::array({1}), 1000000, false)["offers"].empty());
    // A link that still gives a readable archive is not asked for again however old it is; one whose archive
    // failed, or a release with no link, is.
    assert((select(db.get(), nlohmann::json::array({8,9,30}), 4000000, true)["offers"] == nlohmann::json::array({30,9})));
    assert(select(db.get(), nlohmann::json::array({4}), 1000000, true)["archives"].empty());
    const auto rar = select(db.get(), nlohmann::json::array({5}), 1000000, true)["archives"];
    assert(rar.size() == 1 && rar[0]["id"] == 16);
    // An inspection that found nothing to publish is made again once by a build that reads more, and kept after.
    const auto more = select(db.get(), nlohmann::json::array({31}), 1000000, true)["archives"];
    assert(more.size() == 2 && more[0]["id"] == 27 && more[1]["id"] == 26);
    doujin::save_archive(db.get(), {{"id", 27}, {"archive", {{"format", "unknown"}}}, {"now", 1000000}, {"error", nullptr}});
    const auto after = select(db.get(), nlohmann::json::array({31}), 1000001, true)["archives"];
    assert(after.size() == 1 && after[0]["id"] == 26);
    const auto cue = select(db.get(), nlohmann::json::array({6}), 1000000, true)["archives"];
    assert(cue.size() == 1 && cue[0]["id"] == 19);
    const auto retry = select(db.get(), nlohmann::json::array({7}), 1000000, true)["archives"];
    assert(retry.size() == 1 && retry[0]["id"] == 23);
    // The background idle header layer honours the same retry TTL (it would otherwise re-probe a
    // failing copy on every idle tick); never-attempted passes and CUE re-plans are unchanged.
    std::set<std::int64_t> idle;
    const auto idle_jobs = doujin::idle_plan::select(db.get(), doujin::idle_plan::tags, 1000000);
    for (const auto& job : idle_jobs.at("archives")) idle.insert(job.at("id").get<std::int64_t>());
    assert((idle == std::set<std::int64_t>{16, 19, 23}));
    for (const auto& bad : {nlohmann::json::array(), nlohmann::json::array({1,1}),
                            nlohmann::json::array({-1}), nlohmann::json::array({"1"})}) {
        try { (void)select(db.get(), bad, 1000000, true); assert(false); }
        catch (const std::runtime_error&) {}
    }
    auto oversized = nlohmann::json::array();
    for (int i=1;i<=513;++i) oversized.push_back(i);
    try { (void)select(db.get(), oversized, 1000000, true); assert(false); }
    catch (const std::runtime_error&) {}

    // Planning for one release looks at that release's copies, not at every archive the catalog holds: with
    // thousands of other releases fully indexed it answers as quickly, and the same.
    {
        std::string inventory = "[", probes = "{";
        for (int member = 0; member < 40; ++member) {
            const auto path = "Album/" + std::to_string(member) + " - a track with a fairly long name.flac";
            inventory += std::string(member ? "," : "") + "{\"kind\":\"audio_candidate\",\"path\":\"" + path +
                         "\",\"suffix\":\".flac\",\"zip_method\":0,\"uncompressed_bytes\":30000000}";
            probes += std::string(member ? "," : "") + "\"" + path + "\":{\"prefix_status\":\"ok\",\"title\":\"a title\",\"artist\":\"an artist\"}";
        }
        const std::string archive = "{\"format\":\"zip\",\"audio_probes\":" + probes + "},\"header_probe_pass_complete\":true,\"inventory\":" +
                                    inventory + "]}";
        doujin::execute(db.get(), "BEGIN");
        for (int copy = 1000; copy < 4000; ++copy) {
            doujin::write(db.get(), "INSERT INTO copies VALUES (?,?,?,?,?,?,?)",
                {copy, "https://www.mediafire.com/file/x" + std::to_string(copy) + "/Test/file", "mediafire.com", "{}", 999999, nullptr, archive});
            doujin::write(db.get(), "INSERT INTO release_copies VALUES (?,?,1)", {copy, copy});
        }
        doujin::execute(db.get(), "COMMIT");
        const auto began = std::chrono::steady_clock::now();
        const auto again = select(db.get(), nlohmann::json::array({1,2,3,4}), 1000000, true);
        const auto took = std::chrono::duration<double>(std::chrono::steady_clock::now() - began).count();
        assert(again["archives"].size() == 3 && again["archives"][0]["id"] == 11 && again["archives"][2]["id"] == 14);
        assert(took < 0.5);
    }

    // A lookup or an archive read that failed is left alone for a day. When the listener asks for the release
    // again (plays its entry), it is tried again now; what succeeded is still not asked for again.
    {
        doujin::execute(db.get(), "INSERT INTO releases VALUES (40,999990,'Unexpected download offer destination'),(41,999990,NULL),(42,999990,NULL)");
        doujin::execute(db.get(), "INSERT INTO copies VALUES (5000,'https://www.mediafire.com/file/again/Test/file','mediafire.com','{}',999990,'WinHTTP response failed (12002)',NULL)");
        doujin::execute(db.get(), "INSERT INTO release_copies VALUES (41,5000,1)");
        const auto wanted = nlohmann::json::array({40,41,42});
        const auto usual = select(db.get(), wanted, 1000000, true);
        assert(usual["offers"].empty() && usual["archives"].empty());
        const auto again = select(db.get(), wanted, 1000000, true, true);
        assert((again["offers"] == nlohmann::json::array({40})));
        assert(again["archives"].size() == 1 && again["archives"][0]["id"] == 5000);
    }

    // A MediaFire file link is one we can read whatever the uploader named the file.
    assert(doujin::index_plan::usable("https://www.mediafire.com/file/abc123/[C94]+%E3%82%B3+%E2%80%94+Floating+world+%7Bno+cat#%7D+%5BCD-FLAC%5D.zip/file", "mediafire.com", "{}"));
}
