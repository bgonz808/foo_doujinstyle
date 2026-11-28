#pragma once
// Dedicated private catalog pilot. Existing native offer/archive dispatch
// performs all HTTP and catalog commits. This layer selects a fresh single
// job and durably reserves a worst-case budget before it can reach WinHTTP.
#include "catalog_ingest.hpp"
#include "catalog_index_plan.hpp"
#include "census_transport_budget.hpp"
#include <set>
#include <string>

namespace doujin::census_step {
using Json=doujin::Json;
inline constexpr std::int64_t campaign_requests=4096, campaign_bytes=256*1024*1024;
inline constexpr std::int64_t phase_jobs=100, family_requests=2048, family_bytes=128*1024*1024;
inline constexpr char create_sql[]=R"SQL(
CREATE TABLE IF NOT EXISTS catalog_census_campaign (
 id INTEGER PRIMARY KEY CHECK(id=1), cohort TEXT NOT NULL
);
CREATE TABLE IF NOT EXISTS catalog_census_steps (
 id INTEGER PRIMARY KEY, phase TEXT NOT NULL CHECK(phase IN ('offers','archives')),
 target INTEGER NOT NULL, release_id INTEGER NOT NULL,
 family TEXT NOT NULL CHECK(family IN ('site','mediafire','mega')),
 started INTEGER NOT NULL, finished INTEGER,
 state TEXT NOT NULL CHECK(state IN ('inflight','complete','paused')),
 reserved_requests INTEGER NOT NULL, reserved_bytes INTEGER NOT NULL,
 actual_requests INTEGER, actual_bytes INTEGER, actual_sent INTEGER, actual_received INTEGER, outcome TEXT,
 UNIQUE(phase,target)
);
)SQL";

inline bool table_exists(sqlite3* db) {
    auto q=prepare(db,"SELECT 1 FROM sqlite_master WHERE type='table' AND name='catalog_census_steps'");
    return next(q.get());
}

inline void validate(sqlite3* db,const Json& ids,const std::string& phase,std::int64_t now) {
    if (phase!="offers" && phase!="archives") throw std::runtime_error("Invalid census phase");
    if (!ids.is_array() || ids.empty() || ids.size()>1000 || now<0)
        throw std::runtime_error("Invalid census cohort");
    std::set<std::int64_t> seen;
    for (const auto& id:ids) {
        if (!id.is_number_integer() || id<=0 ||
            (id.is_number_unsigned() && id.get<std::uint64_t>()>static_cast<std::uint64_t>(INT64_MAX)) ||
            !seen.insert(id.get<std::int64_t>()).second)
            throw std::runtime_error("Invalid census release identity");
        auto q=query(db,"SELECT 1 FROM releases WHERE id=?",{id});
        if (!next(q.get())) throw std::runtime_error("Census release missing");
    }
}

inline Json select(sqlite3* db,const Json& ids,const std::string& phase) {
    for (const auto& id:ids) {
        if (phase=="offers") {
            auto q=query(db,"SELECT 1 FROM releases WHERE id=? AND offer_checked IS NULL",{id});
            if (!next(q.get()) || post_attempt::pending(db,id.get<std::int64_t>())) continue;
            if (table_exists(db)) {
                auto prior=query(db,"SELECT 1 FROM catalog_census_steps WHERE phase='offers' AND target=?",{id});
                if (next(prior.get())) continue;
            }
            return {{"phase",phase},{"target",id},{"release_id",id},{"family","site"}};
        }
        auto q=query(db,"SELECT DISTINCT c.id,c.share_url,c.host,c.offer FROM copies c "
            "JOIN release_copies rc ON rc.copy_id=c.id WHERE rc.release_id=? AND rc.current=1 "
            "AND c.archive_checked IS NULL AND c.archive IS NULL "
            "AND c.host IN ('mediafire.com','mega.nz') ORDER BY c.id",{id});
        while (next(q.get())) {
            const auto copy=sqlite3_column_int64(q.get(),0);
            if (!index_plan::usable(string_column(q.get(),1),string_column(q.get(),2),string_column(q.get(),3))) continue;
            if (table_exists(db)) {
                auto prior=query(db,"SELECT 1 FROM catalog_census_steps WHERE phase='archives' AND target=?",{copy});
                if (next(prior.get())) continue;
            }
            return {{"phase",phase},{"target",copy},{"release_id",id},{"family",string_column(q.get(),2)=="mediafire.com"?"mediafire":"mega"}};
        }
    }
    return nullptr;
}

inline census_transport::Origin family_origin(const std::string& name) {
    if (name=="site") return census_transport::Origin::site;
    if (name=="mediafire") return census_transport::Origin::mediafire;
    if (name=="mega") return census_transport::Origin::mega;
    throw std::runtime_error("Invalid census family");
}

inline Json status(sqlite3* db) {
    if (!table_exists(db)) return {{"steps",0},{"requests_charged",0},{"bytes_charged",0},{"blocked",false}};
    auto q=prepare(db,"SELECT COUNT(*),COALESCE(SUM(CASE WHEN state='complete' THEN actual_requests ELSE reserved_requests END),0),"
        "COALESCE(SUM(CASE WHEN state='complete' THEN actual_bytes ELSE reserved_bytes END),0),"
        "COALESCE(SUM(state!='complete'),0) FROM catalog_census_steps");
    next(q.get());
    Json result={{"steps",sqlite3_column_int64(q.get(),0)},{"requests_charged",sqlite3_column_int64(q.get(),1)},
        {"bytes_charged",sqlite3_column_int64(q.get(),2)},{"blocked",sqlite3_column_int64(q.get(),3)!=0}};
    q.reset();
    Json families=Json::object();
    for (const auto* name:{"site","mediafire","mega"}) {
        auto f=query(db,"SELECT COALESCE(SUM(CASE WHEN state='complete' THEN actual_requests ELSE reserved_requests END),0),"
            "COALESCE(SUM(CASE WHEN state='complete' THEN actual_bytes ELSE reserved_bytes END),0),"
            "COALESCE(SUM(actual_requests),0),COALESCE(SUM(actual_sent),0),COALESCE(SUM(actual_received),0) "
            "FROM catalog_census_steps WHERE family=?",{name});
        next(f.get());
        families[name]={{"requests_charged",sqlite3_column_int64(f.get(),0)},{"bytes_charged",sqlite3_column_int64(f.get(),1)},
            {"observed_requests",sqlite3_column_int64(f.get(),2)},{"observed_sent",sqlite3_column_int64(f.get(),3)},
            {"observed_received",sqlite3_column_int64(f.get(),4)}};
    }
    result["families"]=std::move(families);
    return result;
}

inline Json reserve(sqlite3* db,const Json& ids,const std::string& phase,std::int64_t now) {
    validate(db,ids,phase,now);
    Transaction tx(db);
    execute(db,create_sql);
    auto cohort=prepare(db,"SELECT cohort FROM catalog_census_campaign WHERE id=1");
    if (next(cohort.get())) {
        if (string_column(cohort.get(),0)!=ids.dump())
            throw std::runtime_error("Census cohort differs from frozen campaign");
    } else {
        write(db,"INSERT INTO catalog_census_campaign VALUES(1,?)",{ids.dump()});
    }
    cohort.reset();
    const auto state=status(db);
    if (state.at("blocked")==true) throw std::runtime_error("Census paused or interrupted: operator review required");
    if (state.at("requests_charged").get<std::int64_t>()>campaign_requests-static_cast<std::int64_t>(census_transport::max_requests) ||
        state.at("bytes_charged").get<std::int64_t>()>campaign_bytes-static_cast<std::int64_t>(census_transport::max_bytes))
        throw std::runtime_error("Census campaign budget exhausted");
    auto prior=query(db,"SELECT COUNT(*),COALESCE(MAX(finished),0) FROM catalog_census_steps WHERE phase=?",{phase});
    next(prior.get());
    if (sqlite3_column_int64(prior.get(),0)>=phase_jobs) throw std::runtime_error("Census phase job budget exhausted");
    prior.reset();
    auto last=prepare(db,"SELECT MAX(finished) FROM catalog_census_steps");
    next(last.get());
    if (sqlite3_column_type(last.get(),0)!=SQLITE_NULL &&
        (now<sqlite3_column_int64(last.get(),0) || now-sqlite3_column_int64(last.get(),0)<2))
        throw std::runtime_error("Census inter-step pacing");
    last.reset();
    auto job=select(db,ids,phase);
    if (job.is_null()) {tx.commit(); return nullptr;}
    const auto family=job.at("family").get<std::string>();
    const auto& usage=state.at("families").at(family);
    if (usage.at("requests_charged").get<std::int64_t>()>family_requests-static_cast<std::int64_t>(census_transport::max_requests) ||
        usage.at("bytes_charged").get<std::int64_t>()>family_bytes-static_cast<std::int64_t>(census_transport::max_bytes))
        throw std::runtime_error("Census provider-family budget exhausted");
    write(db,"INSERT INTO catalog_census_steps(phase,target,release_id,family,started,state,reserved_requests,reserved_bytes) "
        "VALUES(?,?,?,?,?,'inflight',?,?)",
        {phase,job.at("target"),job.at("release_id"),family,now,census_transport::max_requests,census_transport::max_bytes});
    job["step_id"]=sqlite3_last_insert_rowid(db);
    tx.commit();
    return job;
}

inline void finish(sqlite3* db,const Json& job,const census_transport::Budget& budget,
                   const std::string& outcome,std::int64_t now,bool paused) {
    if (outcome!="observed" && outcome!="failed" && outcome!="paused")
        throw std::runtime_error("Invalid census outcome");
    if (budget.total.requests>census_transport::max_requests ||
        budget.total.sent+budget.total.received>census_transport::max_bytes)
        throw std::runtime_error("Census accounting violation");
    const auto expected=static_cast<std::size_t>(family_origin(job.at("family").get<std::string>()));
    for (std::size_t i=0;i<budget.families.size();++i)
        if (i!=expected && (budget.families[i].requests || budget.families[i].sent || budget.families[i].received))
            throw std::runtime_error("Census family accounting violation");
    Transaction tx(db);
    write(db,"UPDATE catalog_census_steps SET state=?,finished=MAX(started,?),actual_requests=?,actual_bytes=?,actual_sent=?,actual_received=?,outcome=? "
        "WHERE id=? AND state='inflight' AND phase=? AND target=?",
        {paused?"paused":"complete",now,budget.total.requests,budget.total.sent+budget.total.received,
         budget.total.sent,budget.total.received,outcome,job.at("step_id"),job.at("phase"),job.at("target")});
    if (sqlite3_changes(db)!=1) throw std::runtime_error("Census reservation lost");
    tx.commit();
}

inline Json summary(const census_transport::Budget& b) {
    Json families=Json::object();
    const std::array<const char*,3> names{"site","mediafire","mega"};
    for (std::size_t i=0;i<names.size();++i) {
        const auto& c=b.families[i];
        families[names[i]]={{"requests",c.requests},{"request_body_bytes",c.sent},{"response_body_bytes",c.received}};
    }
    return {{"requests",b.total.requests},{"request_body_bytes",b.total.sent},{"response_body_bytes",b.total.received},
        {"families",families},{"paused",!b.pause.empty()}};
}
}
