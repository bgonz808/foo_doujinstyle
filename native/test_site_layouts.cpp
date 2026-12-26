// The site's page layouts are rows of one table: each is told from the page, and its readers give the same records.
#include "catalog_chart_job.hpp"
#include "site_discovery.hpp"
#include "site_offers.hpp"

#include <cassert>
#include <stdexcept>
#include <string>

namespace {
using doujin::discovery::charts;
using doujin::discovery::detail;
using doujin::discovery::layout_name;
using doujin::discovery::listing;

template <class Fn> std::string refused(Fn fn) {
    try { fn(); } catch (const std::runtime_error& error) { return error.what(); }
    throw std::runtime_error("Expected a page to be refused");
}

// The earlier layout: a `mainbar`, cards of class gridBox, a table of labelled fields.
const std::string old_listing = R"(<html><head><link rel="icon" href="./favicon.ico"></head><body><mainbar>
  <div class="gridBox"><div class="gridDetails">
    <a href="./?p=page&type=1&id=548">Cloud 9</a><a href="./?p=search&type=artist&result=A">Alstroemeria Records</a>
    <a href="./?p=search&type=tags&result=Touhou">Touhou</a></div>
    <span title="Music Format: FLAC">FLAC</span>
    <form method="post" action="./"><input type="hidden" name="type" value="1"><input type="hidden" name="id" value="548">
      <input type="hidden" name="source" value="0"><button name="download_link" value="x">Download</button></form></div>
  Total Results Found: 1</mainbar></body></html>)";
const std::string old_release = R"(<html><body><mainbar><h2>Cloud 9</h2>
  <span class="pageSpan1">Artist:</span><span class="pageSpan2">Alstroemeria Records</span>
  <span class="pageSpan1">Format:</span><span class="pageSpan2">FLAC</span>
  <span class="pageSpan1">Date Added:</span><span class="pageSpan2">Aug 3rd, 2019</span>
  <span class="pageSpan1">Tags:</span><span class="pageSpan2"><a href="x">Touhou</a><a href="y">Vocal</a></span>
  <form method="post" action="./"><input type="hidden" name="type" value="1"><input type="hidden" name="id" value="548">
    <input type="hidden" name="source" value="0"><button name="download_link" value="Download">Download</button></form>
  </mainbar></body></html>)";

// The layout of 2026-12-25: cards are `article.card`, a release is `article.album`, charts have ids.
const std::string new_form = R"(<form class="dl" method="post" action="./"><input type="hidden" name="do" value="download">)"
    R"(<input type="hidden" name="type" value="1"><input type="hidden" name="id" value="ID"><input type="hidden" name="source" value="0">)"
    R"(<button class="btn" type="submit"><span>Download</span></button></form>)";
std::string form_for(const std::string& id) {
    auto form = new_form;
    form.replace(form.find("ID"), 2, id);
    return form;
}
std::string new_card(const std::string& id, const std::string& title, const std::string& who) {
    return R"(<article class="card"><div class="card-art"><a class="card-cover" href="/music/x"><img src="./thumbs/)" + id +
           R"(.jpg?v=1"></a><span class="badge badge-kind" title="Format">FLAC+CUE</span></div><div class="card-body">)"
           R"(<h3 class="card-title"><a href="/music/x" title="t">)" + title + R"(</a></h3><a class="card-who" href="./?p=circle&amp;type=1&amp;name=w">)" +
           who + R"(</a><div class="tags"><a class="tag" href="./?p=search&amp;source=1&amp;type=tags&amp;result=Piano">Piano</a>)"
           R"(<a class="tag is-more" href="./?p=search&amp;source=1&amp;type=tags&amp;result=Soundtrack">Soundtrack</a></div>)"
           R"(<div class="card-actions">)" + form_for(id) + R"(</div></div></article>)";
}
const std::string new_charts = R"(<aside><div id="top-month" role="tabpanel"><ol class="top">)"
    R"(<li><a class="top-cov" href="/music/a"><img src="./thumbs/32706.jpg?v=1"></a><span class="top-rank r1"><b>1</b></span>)"
    R"(<div class="top-body"><a class="top-title" href="/music/a">First of the month</a><span class="top-who">canoue</span></div>)" +
    form_for("32706") + R"(</li></ol></div><div id="top-all" role="tabpanel" hidden><ol class="top">)"
    R"(<li><div class="top-body"><a class="top-title" href="/music/b">First of all</a><span class="top-who">Someone</span></div>)" +
    form_for("101") + R"(</li><li><div class="top-body"><a class="top-title" href="/music/c">Second of all</a><span class="top-who">Other</span></div>)" +
    form_for("202") + R"(</li></ol></div></aside>)";
std::string new_page(const std::string& klass, const std::string& main) {
    return R"(<!doctype html><html lang="en"><head><link rel="icon" href="./favicon.ico"><link rel="stylesheet" href="v4/assets/app.css"></head>)"
           R"(<body class=")" + klass + R"("><main id="main">)" + main + R"(</main>)" + new_charts + R"(</body></html>)";
}
const std::string new_listing = new_page("page-home src-music", new_card("33147", "SUIREN", "FUTON") + new_card("33148", "Second", "Another"));
const std::string new_release = new_page("page-album src-music",
    R"(<article class="album"><header class="album-hero"><div class="album-head"><div class="album-badges"><span class="badge badge-kind">Album</span>)"
    R"(<span class="badge badge-kind">FLAC</span></div><h1 class="album-title">Cloud 9</h1><div class="album-by">)"
    R"(<a class="album-artist" href="./?p=circle&amp;type=1&amp;name=A">Alstroemeria Records</a></div><div class="album-actions">)" + form_for("548") +
    R"(</div></div></header><section class="panel album-details"><dl class="spec">)"
    R"(<div class="spec-row"><dt><span>Format</span></dt><dd><span class="fact-pills"><span class="fact-pill">FLAC</span></span></dd></div>)"
    R"(<div class="spec-row"><dt><span>Added</span></dt><dd>3 Aug 2019</dd></div><div class="spec-row"><dt><span>Updated</span></dt><dd>24 Jan 2022</dd></div>)"
    R"(<div class="spec-row spec-tags"><dt><span>Tags</span></dt><dd><div class="tags"><a class="tag" href="t">RTS11</a><a class="tag" href="u">Touhou</a></div></dd></div></dl></section>)"
    R"(<section><ol class="tl-list" id="tl-list" hidden><li><span class="tl-n">1</span><span class="tl-body"><span class="tl-name">CLOUD 9</span></span></li>)"
    R"(<li><span class="tl-n">2</span><span class="tl-body"><span class="tl-name">LIGHTS</span></span></li></ol></section>)"
    R"(<section class="album-section">)" + new_card("32142", "Related", "Alstroemeria Records") + R"(</section></article>)");
}  // namespace

int main() {
    // Each page says which layout it is; one that is neither is refused by name.
    assert(layout_name(old_listing) == "2019" && layout_name(old_release) == "2019");
    assert(layout_name(new_listing) == "2026" && layout_name(new_release) == "2026");
    assert(layout_name("<html><body><p>Something else</p></body></html>").empty());
    const auto unknown = refused([] { (void)listing("<html><body><p>Something else</p></body></html>", 20, true); });
    assert(unknown.find("layout is not recognised") != std::string::npos);
    assert(refused([] { (void)detail("<html><body><p>x</p></body></html>", 1, "", ""); }).find("layout is not recognised") != std::string::npos);

    // A listing gives the same records from either layout.
    const auto was = listing(old_listing, 20, true);
    assert(was.at("rows_on_page") == 1 && was.at("total_results") == 1);
    assert(was.at("releases").at(0).at("id") == 548 && was.at("releases").at(0).at("album") == "Cloud 9");
    const auto now = listing(new_listing, 20, true);
    assert(now.at("rows_on_page") == 2 && now.at("releases").size() == 2);
    const auto& first = now.at("releases").at(0);
    assert(first.at("id") == 33147 && first.at("album") == "SUIREN" && first.at("artist") == "FUTON");
    assert(first.at("url") == "https://doujinstyle.com/?p=page&type=1&id=33147");  // the address a release is known by
    assert(first.at("tags") == nlohmann::ordered_json::array({"Piano", "Soundtrack"}));
    assert(first.at("technical").at("advertised_format") == "FLAC+CUE");
    assert(first.at("download_forms").size() == 1 && first.at("download_forms").at(0).at("id") == "33147" &&
           first.at("download_forms").at(0).at("do") == "download");
    assert(now.at("site_icon") == "https://doujinstyle.com/favicon.ico");
    assert(listing(new_listing, 1, false).at("releases").size() == 1 && listing(new_listing, 1, false).at("rows_on_page") == 2);
    // A search that found nothing is no results, not an unreadable page; any other page without cards is refused.
    assert(listing(new_page("page-search src-music", "<p>Nothing</p>"), 20, true).at("total_results") == 0);
    assert(refused([] { (void)listing(new_page("page-home src-music", "<p>Nothing</p>"), 20, true); }).find("no recognizable catalog cards") !=
           std::string::npos);

    // How many there are in all: a search says it; any listing's pager says how many pages.
    const std::string count = R"(<p class="more-count">Showing <span class="more-range">1–20</span> of 7,379</p>)";
    const std::string pager = R"(<nav class="pager" aria-label="Pages"><span class="pg-nums"><span class="pg is-on">1</span>)"
        R"(<a class="pg" href="./?p=home&amp;page=1">2</a><span class="pg-gap">…</span><a class="pg" href="./?p=home&amp;page=1503">1504</a></span>)"
        R"(<a class="pg pg-step" href="./?p=home&amp;page=1" rel="next"><span>Older</span></a></nav>)";
    const auto counted = listing(new_page("page-search src-music", new_card("1", "A", "B") + count + pager), 20, false);
    assert(counted.at("total_results") == 7379 && counted.at("pages") == 1504);
    const auto paged = listing(new_page("page-home src-music", pager + new_card("1", "A", "B")), 20, false);
    assert(paged.at("total_results").is_null() && paged.at("pages") == 1504);
    assert(!now.contains("pages") && !was.contains("pages"));  // not said: not there

    // A release's page says which release it is, for an address that holds no id.
    using doujin::discovery::release_of;
    assert(release_of(new_release) == 548);            // its own, not the related release's
    assert(!release_of(new_listing) && !release_of(old_release) && !release_of("<html></html>"));

    // An address by name is a release whose id its page gives.
    using doujin::discovery::SiteLink;
    const auto named = doujin::discovery::read_link("https://doujinstyle.com/music/alstroemeria-records-cloud-9");
    assert(named && named->kind == SiteLink::Kind::release && named->release == 0 &&
           named->named == "/music/alstroemeria-records-cloud-9");
    assert(doujin::discovery::link_url(*named) == "https://doujinstyle.com/music/alstroemeria-records-cloud-9");
    const auto typed = doujin::discovery::read_link("  www.doujinstyle.com/music/%E5%B0%91-x?utm=1#top \n");
    assert(typed && typed->named == "/music/%E5%B0%91-x");
    assert(!doujin::discovery::read_link("https://doujinstyle.com/music/") &&
           !doujin::discovery::read_link("https://doujinstyle.com/music/a/b") &&
           !doujin::discovery::read_link("https://example.com/music/a") &&
           !doujin::discovery::read_link("https://doujinstyle.com/games/a"));
    const auto by_id = doujin::discovery::read_link("https://doujinstyle.com/?p=page&type=1&id=5");
    assert(by_id && doujin::discovery::link_url(*by_id) == "https://doujinstyle.com/?p=page&type=1&id=5");

    // For a release it does not have, the site answers with a short notice in place of the release, as written
    // here. The refusal is then the site's words, without the remains of its broken closing tag.
    const std::string notice = R"(<html><body><project><mainbar><p><div align="center"><h3 style="font-size:18px;">)"
                               R"(Insufficient information to display content.<//h3></div></p></mainbar><sidebar><h3>This Month</h3>)"
                               R"(<a href="./?p=page&type=1&id=1">Other</a></sidebar></project></body></html>)";
    assert(refused([&] { (void)detail(notice, 33146, "", ""); }) == "DoujinStyle says: Insufficient information to display content.");
    // A page with more to it than a notice is refused in our words, as is one that says nothing.
    const std::string wordy = "<html><body><mainbar><p>" + std::string(300, 'x') + "</p></mainbar></body></html>";
    assert(refused([&] { (void)detail(wordy, 1, "", ""); }) == "DoujinStyle did not return a recognizable release page");
    assert(refused([] { (void)detail("<html><body><mainbar></mainbar></body></html>", 1, "", ""); }) ==
           "DoujinStyle did not return a recognizable release page");
    assert(refused([&] { (void)detail(new_listing, 7, "", ""); }) == "DoujinStyle did not return a recognizable release page");

    // Each layout says what it can be asked for.
    using doujin::discovery::layout_named;
    const auto words = [](std::span<const std::string_view> said) { return std::vector<std::string>(said.begin(), said.end()); };
    const auto* earlier = layout_named("2019");
    const auto* later = layout_named("2026");
    assert(earlier && later && !layout_named("2030") && !layout_named(""));
    assert((words(earlier->asks.kinds) == std::vector<std::string>{"blanket", "tags"}));
    assert(earlier->asks.orders.empty() && earlier->asks.formats.empty() && !earlier->asks.added && !earlier->asks.track_titles);
    assert((words(later->asks.kinds) == std::vector<std::string>{"blanket", "title", "artist", "tags"}));
    assert((words(later->asks.orders) == std::vector<std::string>{"new", "old", "title", "title_za", "who", "who_za", "rating"}));
    assert((words(later->asks.formats) == std::vector<std::string>{"Lossless", "Lossy"}));
    assert(later->asks.added && later->asks.track_titles);
    // A page's layout is asked of the page; what is read of it stays as it was, which the reference readers match.
    using doujin::discovery::layout_name;
    assert(layout_named(layout_name(old_listing)) == earlier && layout_named(layout_name(new_release)) == later);
    assert(!listing(new_listing, 20, true).contains("layout") && !detail(new_release, 548, "", "").contains("layout"));

    // The charts.
    const auto ranked = charts(new_listing).at("charts");
    assert(ranked.at("month").size() == 1 && ranked.at("all").size() == 2);
    assert(ranked.at("month").at(0).at("id") == 32706 && ranked.at("month").at(0).at("album") == "First of the month" &&
           ranked.at("month").at(0).at("artist") == "canoue" && ranked.at("month").at(0).at("chart_rank") == 1);
    assert(ranked.at("all").at(1).at("id") == 202 && ranked.at("all").at(1).at("chart_rank") == 2);
    assert(ranked.at("all").at(1).at("chart_downloads").is_null());  // the layout of 2026 does not say how many: not known
    // A ranking kept with its downloads not known is a ranking; one with a count below nothing is not.
    assert(doujin::chart_job::chart_listing(ranked.at("all").at(1)).at("id") == 202);
    assert(refused([] {
        (void)doujin::chart_job::chart_listing({{"id", 7}, {"album", "A"}, {"chart_rank", 3}, {"chart_downloads", -1}});
    }).find("Invalid persisted chart ranking") != std::string::npos);

    // A release's page.
    const auto old_read = detail(old_release, 548, "", "");
    assert(old_read.at("row").at("album") == "Cloud 9" && old_read.at("row").at("listed_at") == "2019-08-03" &&
           old_read.at("forms").size() == 1 && !old_read.at("forms").at(0).contains("do"));
    const auto read = detail(new_release, 548, "", "");
    const auto& row = read.at("row");
    assert(row.at("id") == 548 && row.at("album") == "Cloud 9" && row.at("artist") == "Alstroemeria Records");
    assert(row.at("technical").at("advertised_format") == "FLAC");
    assert(row.at("listed_at") == "2019-08-03" && row.at("updated_at") == "2022-01-24");
    assert(row.at("tags") == nlohmann::ordered_json::array({"RTS11", "Touhou"}));
    assert(row.at("track_titles") == nlohmann::ordered_json::array({"CLOUD 9", "LIGHTS"}));
    assert(row.at("download_offer") == true);
    // Its own download form only: a related release's is not its.
    assert(read.at("forms").size() == 1);
    const auto& form = read.at("forms").at(0);
    assert(form.at("id") == "548" && form.at("do") == "download" && form.at("method") == "post" &&
           form.at("action") == "https://doujinstyle.com/" && form.at("document_url") == "https://doujinstyle.com/?p=page&type=1&id=548");
    assert(refused([] { (void)detail(new_listing, 548, "", ""); }).find("recognizable release page") != std::string::npos);

    // What is posted for a download: the layout of 2026 names the action in a field; the earlier one in its button.
    using doujin::discovery::offer_content;
    assert(offer_content(form) == "do=download&id=548&type=1&source=0");
    assert(offer_content(old_read.at("forms").at(0)) == "id=548&type=1&source=0&download_link=Download");
}
