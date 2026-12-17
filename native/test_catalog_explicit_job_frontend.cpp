#include "catalog_explicit_job_frontend.hpp"
#include <algorithm>
#include <cassert>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

using namespace doujin::explicit_job;
using Callback = std::function<void(const nlohmann::ordered_json&)>;

static Options opts(Action action) {
    Options o;
    o.db = "catalog.db";
    o.output = "/tmp/download";
    o.root = "canonical-root";
    o.release_id = 52;
    o.action = action;
    return o;
}
static nlohmann::ordered_json listing(std::int64_t id) {
    assert(id == 52);
    return {{"id", id}, {"url", "https://doujinstyle.com/?p=page&type=1&id=52"}};
}
static void must_reject(const std::function<void()>& action) {
    bool rejected = false;
    try { action(); } catch (const std::exception&) { rejected = true; }
    assert(rejected);
}
static nlohmann::ordered_json offer_reply(const std::string& error = "") {
    const nlohmann::ordered_json item{{"id",52},{"offers",error.empty() ? nlohmann::ordered_json::array({nlohmann::ordered_json{{"host","mediafire.com"}}}) : nlohmann::ordered_json::array()},
                    {"error",error.empty() ? nlohmann::ordered_json() : nlohmann::ordered_json(error)}, {"statuses",nlohmann::ordered_json::array()}};
    return {{"results",nlohmann::ordered_json::array({item})},{"cancelled",false},{"rate_limited",false}};
}
static nlohmann::ordered_json copy(std::int64_t id=71, std::string url="https://www.mediafire.com/file/abc123/pack.zip/file") {
    return {{"id",id},{"url",std::move(url)},{"host","mediafire.com"},{"filename","pack.zip"}};
}
static nlohmann::ordered_json archive_event(std::int64_t copy_id, bool ok = true, const std::string& error = "") {
    return {{"id",copy_id},{"ids",nlohmann::ordered_json::array({52})},
            {"ok",ok},{"error",ok ? nlohmann::ordered_json() : nlohmann::ordered_json(error)},
            {"format",ok ? nlohmann::ordered_json("zip"):nlohmann::ordered_json()},
            {"audio_members",ok ? nlohmann::ordered_json(2):nlohmann::ordered_json()},
            {"archive_http",ok ? nlohmann::ordered_json{{"body_bytes",4096}}:nlohmann::ordered_json()},
            {"cover_payload",nlohmann::ordered_json()}};
}
static nlohmann::ordered_json archive_terminal(const nlohmann::ordered_json& event) {
    auto compact=event;compact.erase("cover_payload");
    return {{"events",nlohmann::ordered_json::array({compact})},{"attempted",1},{"selected",1},
            {"cancelled",false},{"rate_limited",false}};
}
static nlohmann::ordered_json publication() {
    return {{"references",2},{"written",1},
            {"notifications",nlohmann::ordered_json::array({nlohmann::ordered_json::array({52,"52-first.djt",true}),
                                           nlohmann::ordered_json::array({52,"52-second.djt",false})})}};
}
int main() {
    std::vector<std::string> messages;
    auto emit=[&](std::string line){messages.push_back(std::move(line));};
    {
        int requests=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&) -> nlohmann::ordered_json {
            ++requests;
            assert(cmd.at("db")=="catalog.db");
            assert(cmd.at("operation")=="archive_download_job");
            return {{"status","saved"},{"archive",{{"path","/tmp/download/abc.zip"},
                    {"size",2048},{"authenticated",false},{"integrity","transport_and_length_only"}}}};
        };
        download(opts(Action::download),submit,listing,emit);
        assert(requests==1);
        assert(messages.back().find("2.00 KiB HTTPS transfer; no whole-file MAC)")!=std::string::npos);
    }
    messages.clear();
    {
        int offers=0,downloads=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&) -> nlohmann::ordered_json {
            const auto op=cmd.at("operation").get<std::string>();
            if(op=="catalog_offer_batch"){
                ++offers;assert(cmd.at("all_forms")==true);
                return offer_reply();
            }
            assert(op=="archive_download_job");
            ++downloads;
            if(downloads==1)return {{"status","no_offer"}};
            return {{"status","saved"},{"archive",{{"path","/tmp/download/mega.zip"},
                {"size",0},{"authenticated",true}}}};
        };
        download(opts(Action::download),submit,listing,emit);
        assert(offers==1 && downloads==2);
        assert(messages.back().find("authenticated with MEGA MAC")!=std::string::npos);
    }
    messages.clear();
    {
        int offers=0,downloads=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&) -> nlohmann::ordered_json {
            if(cmd.at("operation")=="archive_download_job"){++downloads;return {{"status","no_offer"}};}
            ++offers;return offer_reply("Previous POST outcome unresolved; manual review required");
        };
        must_reject([&]{ download(opts(Action::download),submit,listing,emit); });
        assert(offers==1 && downloads==1 && messages.empty());
    }
    {
        auto bad=[](const nlohmann::ordered_json&,const Callback&) -> nlohmann::ordered_json {
            return {{"status","saved"},{"archive",{{"path","/tmp/x"},{"size",1},
                       {"authenticated",true},{"integrity","transport_and_length_only"}}}};
        };
        must_reject([&]{download(opts(Action::download),bad,listing,emit);});
    }
    {
        messages.clear();
        std::vector<std::string> calls;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json{
            const auto op=cmd.at("operation").get<std::string>();
            calls.push_back(op);
            if(op=="archive_download_plan")return {{"status","ready"},{"copy",copy()}};
            if(op=="catalog_archive_dispatch"){
                assert(cmd.at("workers")==1 && cmd.at("cover")==false);
                assert(cmd.at("ids")==nlohmann::ordered_json::array({52}));
                auto e=archive_event(71);cb(e);return archive_terminal(e);
            }
            assert(op=="publish_many");
            assert(cmd.at("copy_id")==71 && cmd.at("root")=="canonical-root");
            return publication();
        };
        repair(opts(Action::repair),submit,listing,emit);
        assert(calls==std::vector<std::string>({"archive_download_plan","catalog_archive_dispatch","publish_many"}));
        assert(messages.at(messages.size()-3)=="\x1c" "52\t52-first.djt");
        assert(messages.at(messages.size()-2)=="\x1c" "52\t52-second.djt");
        assert(messages.back().find("1 references updated, 2 queued for reload")!=std::string::npos);
    }
    {
        // Republishing asks the catalog alone: one publication, no plan, no offer, no archive read.
        messages.clear();
        std::vector<std::string> calls;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&)->nlohmann::ordered_json{
            calls.push_back(cmd.at("operation").get<std::string>());
            assert(cmd.at("operation")=="publish_many");
            assert(cmd.at("copy_id").is_null() && cmd.at("root")=="canonical-root");
            assert(cmd.at("ids")==nlohmann::ordered_json::array({52}));
            return publication();
        };
        republish(opts(Action::republish),submit,listing,emit);
        assert(calls==std::vector<std::string>({"publish_many"}));
        assert(messages.at(messages.size()-3)=="\x1c" "52\t52-first.djt");
        assert(messages.at(messages.size()-2)=="\x1c" "52\t52-second.djt");
        assert(messages.back().find("Republished")!=std::string::npos);
        // A reference whose contents changed is named once more, marked, before the list of all of them.
        assert(std::count_if(messages.begin(),messages.end(),[](const std::string& m){return m.starts_with('\x19');})==1);
        assert(messages.back().find("1 references updated, 2 queued for reload")!=std::string::npos);
        const auto missing=[](std::int64_t)->nlohmann::ordered_json{return nullptr;};
        must_reject([&]{republish(opts(Action::republish),submit,missing,emit);});
        assert(calls.size()==1);
    }
    {
        messages.clear();
        int plans=0,offers=0,probes=0,publishes=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json {
            const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan"){
                ++plans;
                if(plans==1) return {{"status","ready"},{"copy",copy()}};
                assert(cmd.at("exclude")=="https://www.mediafire.com/file/abc123/pack.zip/file");
                return {{"status","ready"},{"copy",copy(72,"https://www.mediafire.com/file/replacement/pack.zip/file")}};
            }
            if(op=="catalog_offer_batch"){++offers;assert(cmd.at("all_forms")==false);return offer_reply();}
            if(op=="catalog_archive_dispatch"){
                ++probes;auto e=archive_event(probes==1?71:72,probes!=1,"HTTP 403");cb(e);return archive_terminal(e);
            }
            ++publishes;assert(cmd.at("copy_id")==72);return publication();
        };
        repair(opts(Action::repair),submit,listing,emit);
        assert(plans==2 && offers==1 && probes==2 && publishes==1);
    }
    {
        // Repair with an art cache saves the archive's front cover like search indexing does,
        // so tracks in archives without a directory (RAR) get their art without a network read.
        messages.clear();
        auto o=opts(Action::repair);o.artwork="/tmp/art";
        std::vector<std::pair<std::int64_t,std::string>> saved;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json{
            const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan")return {{"status","ready"},{"copy",copy()}};
            if(op=="catalog_archive_dispatch"){
                assert(cmd.at("cover")==true);
                auto e=archive_event(71);e["cover_payload"]="ffd8ffe0";cb(e);return archive_terminal(e);
            }
            return publication();
        };
        repair(o,submit,listing,emit,[&](std::int64_t id,const std::string& hex){saved.emplace_back(id,hex);});
        assert((saved==std::vector<std::pair<std::int64_t,std::string>>{{52,"ffd8ffe0"}}));
    }
    {
        messages.clear();
        int submits=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json{
            ++submits; const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan")return {{"status","ready"},{"copy",copy()}};
            if(op=="catalog_archive_dispatch") {
                auto e=archive_event(71);
                cb(e);
                auto result=archive_terminal(e);
                result["cancelled"]=true;
                return result;
            }
            throw std::runtime_error("Publication after cancellation");
        };
        must_reject([&]{repair(opts(Action::repair),submit,listing,emit);});
        assert(submits==2 && messages.empty());
    }
    {
        messages.clear();
        int submits=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json{
            ++submits; const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan")return {{"status","ready"},{"copy",copy()}};
            if(op=="catalog_archive_dispatch"){auto e=archive_event(71);cb(e);return archive_terminal(e);}
            return {{"references",2},{"written",1},
                    {"notifications",nlohmann::ordered_json::array({nlohmann::ordered_json::array({99,"wrong.djt",true})})}};
        };
        must_reject([&]{repair(opts(Action::repair),submit,listing,emit);});
        assert(submits==3);
        assert(std::none_of(messages.begin(),messages.end(),[](const auto& s){return s.starts_with("\x1c");}));
    }
    // Input validation is a security boundary, not only a pretty error.
    {
        auto invalid = opts(Action::download); invalid.release_id = 0;
        must_reject([&]{ check_options(invalid); });
        invalid = opts(Action::download); invalid.db.clear();
        must_reject([&]{ check_options(invalid); });
        must_reject([&]{ (void)checked_path(nlohmann::ordered_json(7)); });
        must_reject([&]{ (void)checked_path(nlohmann::ordered_json("/tmp/bad\npath")); });
        must_reject([&]{ (void)checked_path(nlohmann::ordered_json("")); });
        must_reject([&]{ (void)checked_copy(nlohmann::ordered_json{{"status","missing_release"}},52); });
        must_reject([&]{ (void)checked_copy(nlohmann::ordered_json{{"status","ready"},{"copy",{{"id",17},
            {"url","https://www.mediafire.com/file/abc"},{"host","fake.example"}}}},52); });
        assert(checked_copy(nlohmann::ordered_json{{"status","no_offer"}},52).is_null());
    }
    // Ambiguous native POST state must fail and never trigger another request.
    {
        const auto good = offer_reply();
        auto bad=good; bad["cancelled"]=true;
        must_reject([&]{ (void)checked_offer(bad,52); });
        bad=good; bad["rate_limited"]=true;
        must_reject([&]{ (void)checked_offer(bad,52); });
        bad=good; bad["results"]=nlohmann::ordered_json::array();
        must_reject([&]{ (void)checked_offer(bad,52); });
        bad=good; bad["results"][0]["id"]=53;
        must_reject([&]{ (void)checked_offer(bad,52); });
        int requests=0;
        bool previously_refreshed=false;
        auto submit=[&](nlohmann::ordered_json req,const Callback&)->nlohmann::ordered_json {
            ++requests; assert(req.at("all_forms")==false); return offer_reply();
        };
        auto o=opts(Action::repair);
        refresh_offer_once(o,submit,previously_refreshed,false);
        must_reject([&]{ refresh_offer_once(o,submit,previously_refreshed,false); });
        assert(requests==1);
    }
    // A completed request that still finds no offer cannot enter a POST loop.
    {
        messages.clear();
        int offers=0,downloads=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&)->nlohmann::ordered_json {
            if(cmd.at("operation")=="archive_download_job"){
                ++downloads; return {{"status","no_offer"}};
            }
            ++offers; return offer_reply();
        };
        must_reject([&]{ download(opts(Action::download),submit,listing,emit); });
        assert(offers==1 && downloads==2 && messages.empty());
    }
    // No published output on malformed integrity; don't claim a MAC on HTTPS.
    {
        messages.clear();
        auto submit=[&](const nlohmann::ordered_json&,const Callback&)->nlohmann::ordered_json {
            return {{"status","saved"},{"archive",{{"path","/tmp/claimed.zip"},
                {"size",10},{"authenticated",false},{"integrity","verified_mac"}}}};
        };
        must_reject([&]{ download(opts(Action::download),submit,listing,emit); });
        assert(messages.empty());
    }
    {
        messages.clear();
        int refreshes=0,plans=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback&)->nlohmann::ordered_json {
            if(cmd.at("operation")=="archive_download_plan"){
                ++plans; return {{"status","no_offer"}};
            }
            ++refreshes; return offer_reply();
        };
        must_reject([&]{ repair(opts(Action::repair),submit,listing,emit); });
        assert(refreshes==1 && plans==2 && messages.empty());
    }
    // The event must be committed, for the selected copy, and present in the
    // final response. Neither a duplicate nor terminal mismatch is publishable.
    {
        messages.clear();
        int requested=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json {
            ++requested;
            if(cmd.at("operation")=="archive_download_plan")
                return {{"status","ready"},{"copy",copy()}};
            if(cmd.at("operation")=="catalog_archive_dispatch"){
                auto evt=archive_event(72); cb(evt);
                return archive_terminal(evt);
            }
            throw std::runtime_error("Unexpected publish after forged event");
        };
        must_reject([&]{ repair(opts(Action::repair),submit,listing,emit); });
        assert(requested==2 && messages.empty());
    }
    {
        messages.clear();
        int requested=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json {
            ++requested;
            if(cmd.at("operation")=="archive_download_plan")
                return {{"status","ready"},{"copy",copy()}};
            if(cmd.at("operation")=="catalog_archive_dispatch"){
                auto evt=archive_event(71); cb(evt);
                auto term=archive_terminal(evt);
                term["attempted"]=0;
                return term;
            }
            throw std::runtime_error("Unexpected publish after incomplete dispatch");
        };
        must_reject([&]{ repair(opts(Action::repair),submit,listing,emit); });
        assert(requested==2 && messages.empty());
    }
    // 403 with a replacement identical to the original must never silently
    // reuse the stale share or perform unlimited provider POST retries.
    {
        messages.clear();
        int plans=0, refreshes=0, archives=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json {
            const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan"){++plans;return {{"status","ready"},{"copy",copy()}};}
            if(op=="catalog_offer_batch"){++refreshes;return offer_reply();}
            if(op=="catalog_archive_dispatch"){
                ++archives;auto evt=archive_event(71,false,"HTTP 403");
                cb(evt);return archive_terminal(evt);
            }
            throw std::runtime_error("Unexpected publish after no replacement");
        };
        must_reject([&]{ repair(opts(Action::repair),submit,listing,emit); });
        assert(plans==2 && refreshes==1 && archives==1);
    }
    // A malformed notification must not partially emit playlist reloads.
    {
        messages.clear();
        int calls=0;
        auto submit=[&](nlohmann::ordered_json cmd,const Callback& cb)->nlohmann::ordered_json {
            ++calls;
            const auto op=cmd.at("operation").get<std::string>();
            if(op=="archive_download_plan")return {{"status","ready"},{"copy",copy()}};
            if(op=="catalog_archive_dispatch"){
                auto evt=archive_event(71);cb(evt);return archive_terminal(evt);
            }
            auto published=publication();
            published["notifications"][1][1]="evil\nname.djt";
            return published;
        };
        must_reject([&]{ repair(opts(Action::repair),submit,listing,emit); });
        assert(calls==3);
        assert(std::none_of(messages.begin(),messages.end(),[](const auto& line){
            return line.starts_with("\x1c");
        }));
    }

}
