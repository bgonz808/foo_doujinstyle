// Exercise production native index planning, offer execution, archive dispatch
// and commits at corpus scale. Only network fetch callbacks are fixtures.
#include "catalog_index_dispatch.hpp"
#include "catalog_archive_dispatch.hpp"
#include "catalog_idle_plan.hpp"
#include <cassert>
#include <filesystem>
#include <iostream>
#include <random>
#include <set>

using namespace doujin;
static constexpr std::int64_t stamp=1700000000;
static std::int64_t scalar(sqlite3* db,const char* sql) {
    auto q=prepare(db,sql);
    assert(next(q.get()));
    return sqlite3_column_int64(q.get(),0);
}
static nlohmann::ordered_json releases(int first,int last) {
    auto ids=nlohmann::ordered_json::array();
    for(int id=first;id<=last;++id) ids.push_back(id);
    return ids;
}
int main() {
    const auto folder=std::filesystem::temp_directory_path()/
        ("doujin-index-corpus-"+std::to_string(std::random_device{}())+"-"+std::to_string(std::random_device{}()));
    assert(std::filesystem::create_directory(folder));
    const auto path=(folder/"catalog.sqlite").string();
    {
        auto db=connect(path,SQLITE_OPEN_CREATE|SQLITE_OPEN_READWRITE);
        initialize_catalog(db.get(),{{"wal",false},{"legacy",nlohmann::ordered_json::array()}});
        Transaction tx(db.get());
        for(int id=1;id<=1000;++id)
            save_listing(db.get(),{{"id",id},{"url","https://doujinstyle.com/?p=page&type=1&id="+std::to_string(id)}},stamp);
        tx.commit();
    }
    std::set<std::int64_t> offer_events,archive_events;
    for(int first=1;first<=1000;first+=250) {
        auto db=connect(path,SQLITE_OPEN_READWRITE);
        const auto ids=releases(first,first+249);
        const auto before=index_plan::select(db.get(),ids,stamp,true);
        assert(before.at("offers").size()==250 && before.at("archives").empty());
        const auto offers=index_dispatch::run(db.get(),ids,1,stamp,
            [](const offer_executor::Task& task,const std::stop_token&) {
                const auto group=(task.id-1)/10;
                auto suffix=std::to_string(group);
                auto handle=std::string(8-suffix.size(),'A')+suffix;
                const std::array<std::string,3> urls{
                    "https://www.mediafire.com/file/fixture"+suffix+"/album.zip/file",
                    "https://mega.nz/file/"+handle+"#"+std::string(43,'A'),
                    "https://example.org/fixture/"+std::to_string(task.id)+".7z"};
                auto found=nlohmann::ordered_json::array();
                for(std::size_t i=0;i<urls.size();++i)
                    found.push_back(nlohmann::ordered_json::array({i?"doujinstyle:"+std::to_string(i):"doujinstyle",
                        discovery::describe_offer(urls[i]),urls[i]}));
                return nlohmann::ordered_json{{"observation",nullptr},{"offers",found},{"error",nullptr}};
            },[&](const nlohmann::ordered_json& event) {
                const auto id=event.at("id").get<std::int64_t>();
                assert(offer_events.insert(id).second);
                auto q=query(db.get(),"SELECT offer_checked FROM releases WHERE id=?",{id});
                assert(next(q.get()) && sqlite3_column_int64(q.get(),0)==stamp);
            });
        assert(offers.at("events").size()==250 && offers.at("archives").size()==50);
        assert(offers.at("rate_limited")==false && offers.at("cancelled")==false);
        const auto inspected=archive_dispatch::run(db.get(),offers.at("archives"),ids,1,stamp,
            [](const archive_dispatch::Task& task,const std::stop_token&) {
                assert(!task.headers && !task.cover);
                assert(task.referrer.starts_with("https://doujinstyle.com/?p=page"));
                assert(task.ids.size()==10);
                auto archive=nlohmann::ordered_json{{"format",task.url.find("mediafire.com")!=std::string::npos?"zip":"7z"},
                    {"archive_http",{{"body_bytes",65557},{"requests",1}}}};
                if(archive.at("format")=="zip") {
                    archive["audio_members"]=2;
                    archive["members"]=2;
                    archive["inventory"]=nlohmann::ordered_json::array({
                        nlohmann::ordered_json{{"path","one.flac"},{"kind","audio_candidate"},{"zip_method",8},{"zip_header_offset",0},{"encrypted",false}},
                        nlohmann::ordered_json{{"path","two.mp3"},{"kind","audio_candidate"},{"zip_method",0},{"zip_header_offset",100},{"encrypted",false}}});
                }
                return nlohmann::ordered_json{{"archive",archive},{"error",nullptr}};
            },[&](const nlohmann::json& event) {
                const auto id=event.at("id").get<std::int64_t>();
                assert(archive_events.insert(id).second);
                auto q=query(db.get(),"SELECT archive_checked FROM copies WHERE id=?",{id});
                assert(next(q.get()) && sqlite3_column_int64(q.get(),0)==stamp);
            },{},false,false);
        assert(inspected.at("attempted")==50 && inspected.at("rate_limited")==false);
    }
    {
        auto db=connect(path,SQLITE_OPEN_READWRITE);
        assert(offer_events.size()==1000 && archive_events.size()==200);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM releases WHERE offer_checked IS NOT NULL")==1000);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM copies")==1200);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM release_copies WHERE current=1")==3000);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM copies WHERE host='example.org' AND archive_checked IS NULL")==1000);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM copies WHERE archive_checked IS NOT NULL")==200);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM copies WHERE json_extract(archive,'$.format')='zip'")==100);
        assert(scalar(db.get(),"SELECT COUNT(*) FROM copies WHERE json_extract(archive,'$.format')='7z'")==100);
        // The foreground planner intentionally requests missing header probes;
        // the existing directory-only idle layer must not re-inspect them.
        for(int first=1;first<=1000;first+=250)
            assert(index_plan::select(db.get(),releases(first,first+249),stamp+1,true).at("offers").empty());
        assert(idle_plan::select(db.get(),idle_plan::zip).at("archives").empty());
        auto check=prepare(db.get(),"PRAGMA integrity_check");
        assert(next(check.get()) && string_column(check.get(),0)=="ok");
        auto fk=prepare(db.get(),"PRAGMA foreign_key_check");
        assert(!next(fk.get()));
    }
    std::filesystem::remove_all(folder);
    std::cout<<"INDEX-CORPUS fixture releases=1000 copies=1200 archives=200 unsupported=1000 current_links=3000\n";
}
