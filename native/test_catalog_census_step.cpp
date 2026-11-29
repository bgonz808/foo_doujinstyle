#include "catalog_census_step.hpp"
#include <cassert>
#include <iostream>
#include <filesystem>
#include <random>

using namespace doujin;
using namespace doujin::census_step;
template<class F> void rejects(F f) {
    bool rejected=false;
    try { f(); } catch (const std::runtime_error&) {rejected=true;}
    assert(rejected);
}

int main() {
    auto db=connect(":memory:",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    initialize_catalog(db.get(),{{"wal",false},{"legacy",Json::array()}});
    for (int id=1;id<=4;++id)
        write(db.get(),"INSERT INTO releases(id,listing,seen) VALUES(?,'{}',1)",{id});
    auto ids=Json::array({2,1,3,4});
    assert(status(db.get()).at("steps")==0);
    auto job=reserve(db.get(),ids,"offers",100);
    assert(job.at("target")==2 && status(db.get()).at("blocked")==true);
    assert(status(db.get()).at("requests_charged")==census_transport::max_requests);
    rejects([&]{reserve(db.get(),ids,"offers",200);});
    census_transport::Budget b(false);
    b.begin("doujinstyle.com",true,443,100);
    b.received(500);
    write(db.get(),"UPDATE releases SET offer_checked=100 WHERE id=2");
    finish(db.get(),job,b,"observed",101,false);
    assert(status(db.get()).at("blocked")==false);
    assert(status(db.get()).at("bytes_charged")==600);
    rejects([&]{reserve(db.get(),ids,"offers",102);});
    rejects([&]{reserve(db.get(),Json::array({1,2,3,4}),"offers",103);});
    assert(status(db.get()).at("families").at("site").at("observed_received")==500);
    auto next_job=reserve(db.get(),ids,"offers",103);
    assert(next_job.at("target")==1);
    census_transport::Budget paused(false);
    paused.begin("doujinstyle.com",true,443,0);
    rejects([&]{paused.status(429);});
    rejects([&]{paused.begin("doujinstyle.com",true,443,0);});
    finish(db.get(),next_job,paused,"paused",104,true);
    assert(status(db.get()).at("blocked")==true);
    rejects([&]{reserve(db.get(),ids,"offers",1000);});

    auto db2=connect(":memory:",SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE);
    initialize_catalog(db2.get(),{{"wal",false},{"legacy",Json::array()}});
    for (int id=1;id<=3;++id)
        write(db2.get(),"INSERT INTO releases(id,listing,seen) VALUES(?,'{}',1)",{id});
    execute(db2.get(),"INSERT INTO catalog_post_attempts VALUES(1,'owner',1,1)");
    execute(db2.get(),"INSERT INTO copies(id,destination,share_url,host,offer) VALUES"
        "(1,'a','https://www.mediafire.com/file/abc/name.zip/file','mediafire.com','{}'),"
        "(2,'b','https://unknown.example/file','unknown.example','{}')");
    execute(db2.get(),"INSERT INTO release_copies VALUES(1,1,'a',1,1,1),(2,1,'b',1,1,1),(2,2,'a',1,1,1)");
    assert(select(db2.get(),Json::array({1,2,3}),"offers").at("target")==2);
    auto archive=reserve(db2.get(),Json::array({2,1}),"archives",200);
    assert(archive.at("target")==1 && archive.at("release_id")==2);
    census_transport::Budget bytes(false);
    bytes.begin("www.mediafire.com",true,443,0);
    const auto cap=bytes.limit(census_transport::max_bytes);
    assert(cap==census_transport::origin_bytes);
    bytes.received(cap);
    rejects([&]{bytes.limit(1);});
    assert(!bytes.pause.empty());
    census_transport::Budget denied(false);
    rejects([&]{denied.begin("mediafire.com.evil.example",true,443,0);});
    assert(denied.total.requests==0);
    census_transport::Budget calls(false);
    for(std::uint64_t i=0;i<census_transport::origin_requests;++i)
        calls.begin("g.api.mega.co.nz",true,443,0);
    rejects([&]{calls.begin("x.userstorage.mega.nz",true,443,0);});
    assert(calls.total.requests==census_transport::origin_requests);
    assert(census_transport::current==nullptr);
    {census_transport::Scope scope(&calls);assert(census_transport::current==&calls);}
    assert(census_transport::current==nullptr);
    census_transport::Budget path_policy(false,census_transport::Origin::site,10,"User-agent: *\nDisallow: /private");
    rejects([&]{path_policy.begin("doujinstyle.com",true,443,0,"/private");});
    assert(path_policy.total.requests==0);
    census_transport::Budget wrong(false,census_transport::Origin::site);
    rejects([&]{wrong.begin("www.mediafire.com",true,443,0);});
    assert(wrong.total.requests==0);
    // Exercise an interrupted native reservation across actual database close
    // and reopen. No simulated in-memory restart or implicit lease reclaim.
    const auto folder=std::filesystem::temp_directory_path()/
        ("doujin-census-contract-"+std::to_string(std::random_device{}())+"-"+std::to_string(std::random_device{}()));
    assert(std::filesystem::create_directory(folder));
    const auto path=(folder/"catalog.sqlite").string();
    {
        auto persisted=connect(path,SQLITE_OPEN_CREATE|SQLITE_OPEN_READWRITE);
        initialize_catalog(persisted.get(),{{"wal",false},{"legacy",Json::array()}});
        execute(persisted.get(),"INSERT INTO releases(id,listing,seen) VALUES(1,'{}',1)");
        auto held=reserve(persisted.get(),Json::array({1}),"offers",100);
        assert(held.at("target")==1);
    }
    {
        auto persisted=connect(path,SQLITE_OPEN_READWRITE);
        assert(status(persisted.get()).at("blocked")==true);
        assert(status(persisted.get()).at("families").at("site").at("requests_charged")==census_transport::max_requests);
        rejects([&]{reserve(persisted.get(),Json::array({1}),"offers",100000);});
    }
    std::filesystem::remove_all(folder);
    std::cout<<"CENSUS-STEP contract passed\n";
}
