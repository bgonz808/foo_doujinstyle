#include "catalog_chart_frontend.hpp"
#include <cassert>
#include <string>
#include <vector>


int main() {
    doujin::search_frontend::Options opt;
    opt.db = "mock.db";
    opt.output = "/tmp/out";
    opt.result_rows = true;
    std::vector<std::string> messages;
    int publishing = 0;
    const nlohmann::ordered_json row{{"id", 52}, {"album", "Fixture Chart Album"},
                   {"_native_ui_date", "2026/11/23"},
                   {"chart_rank", 1}, {"chart_downloads", 125000}};
    nlohmann::ordered_json chart{{"kind", "chart_stage"}, {"period", "month"},
               {"source", "cached"}, {"releases", nlohmann::ordered_json::array({row})},
               {"ranks", nlohmann::ordered_json::array({nlohmann::ordered_json{{"id",52}, {"chart_rank",1}, {"chart_downloads",125000}}})},
               {"site_icon", nullptr}};
    auto submit = [&](nlohmann::ordered_json request, const std::function<void(const nlohmann::ordered_json&)>& on_event) -> nlohmann::ordered_json {
        const auto operation = request.at("operation").get<std::string>();
        if (operation == "catalog_chart_job") {
            assert(on_event);
            on_event(chart);
            return {{"stages", nlohmann::ordered_json::array({chart})}, {"warnings", nlohmann::ordered_json::array()}};
        }
        if (operation == "publish_many") {
            ++publishing;
            return {{"references", 0}, {"written", 0}, {"notifications", nlohmann::ordered_json::array()}};
        }
        if (operation == "catalog_index_dispatch")
            return {{"events", nlohmann::ordered_json::array()}, {"offers_count", 0},
                    {"initial_archives_count", 0}, {"archives", nlohmann::ordered_json::array()},
                    {"cancelled", false}, {"rate_limited", false}};
        throw std::runtime_error("Unexpected chart operation");
    };
    auto emit=[&](std::string line){ messages.push_back(std::move(line)); };
    const auto totals = doujin::chart_frontend::run(
        opt, "month", submit, emit,
        [&](std::int64_t) -> nlohmann::ordered_json { return row; },  // NOLINT(performance-no-automatic-move): lambdas don't move captures
        [&](std::int64_t, const std::string&){},
        [&](std::int64_t, const std::string&){});
    assert(totals.listings == 1 && publishing == 2);
    // A rank whose downloads are not known is the rank alone, and is kept as such.
    {
        using doujin::chart_job::chart_listing;
        const nlohmann::ordered_json unknown{{"id", 7}, {"album", "A"}, {"chart_rank", 3}, {"chart_downloads", nullptr}};
        assert(chart_listing(unknown).at("id") == 7);
        bool refused = false;
        try { (void)chart_listing({{"id", 7}, {"album", "A"}, {"chart_rank", 3}, {"chart_downloads", -1}}); }
        catch (const std::runtime_error&) { refused = true; }
        assert(refused);
        const auto shown = doujin::search_frontend::record(unknown);
        assert(shown.find("\t#3\t") != std::string::npos && shown.find("downloads") == std::string::npos);
    }
    bool saw_ids=false,saw_rank=false,saw_caption=false;
    for (const auto& line:messages){
        saw_ids |= line == "\x15" "52";
        saw_rank |= line.find("#1 · 125,000 downloads") != std::string::npos;
        saw_caption |= line.find("This Month  •  1 ranked releases  •  cached") != std::string::npos;
    }
    assert(saw_ids && saw_rank && saw_caption);
    bool rejected=false;
    try { (void)doujin::chart_frontend::run(opt,"not_a_chart",submit,emit,
                [&](std::int64_t)->nlohmann::ordered_json{return row;},  // NOLINT(performance-no-automatic-move): lambdas don't move captures
                [&](std::int64_t,const std::string&){},[&](std::int64_t,const std::string&){}); }
    catch (const std::runtime_error&){ rejected=true; }
    assert(rejected);
}
