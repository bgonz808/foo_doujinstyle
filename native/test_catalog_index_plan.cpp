#include "catalog_index_plan.hpp"
#include "catalog_idle_plan.hpp"
#include <set>
#include <cassert>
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
    auto exec = [&](const char* sql) {
        char* error = nullptr;
        if (sqlite3_exec(db.get(), sql, nullptr, nullptr, &error) != SQLITE_OK) {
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
         "(17,'https://www.mediafire.com/file/pqr/Test/file','mediafire.com','{}',999999,NULL,'{\"format\":\"7z\"}'),"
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
}
