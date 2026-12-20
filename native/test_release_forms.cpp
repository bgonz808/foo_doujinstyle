#include "site_offers.hpp"

#include <cassert>
#include <string>
#include <vector>

int main() {
    using doujin::discovery::OfferResponse;
    using doujin::discovery::ReleaseOffers;
    const auto allowed = [](std::string_view url) { return doujin::discovery::site_url(url); };
    const auto page_url = doujin::discovery::release_url(5);

    // A release's page, read once: its details and its download forms as they stand on the page.
    const std::string body =
        "<mainbar><h2>Album Five</h2><span class='pageSpan1'>Artist:</span><span class='pageSpan2'>Someone</span>"
        "<form method='post' action='/'><input type='hidden' name='id' value='5'><input type='hidden' name='type' value='1'>"
        "<input type='hidden' name='source' value='1'><input type='submit' name='download_link' value='Download'></form></mainbar>";
    const auto read = doujin::discovery::page_read(5, doujin::discovery::ReleaseDocument{200, body, page_url, ""});
    assert(read.at("observation").at("id") == 5 && read.at("observation").at("album") == "Album Five");
    const auto& forms = read.at("observation").at("download_forms");
    assert(forms.size() == 1 && forms.at(0).at("source") == "1" && forms.at(0).at("method") == "post");
    assert(forms.at(0).at("document_url") == page_url && forms.at(0).at("button_value") == "Download");
    assert(read.at("offers").empty() && read.at("error").is_null());   // nothing was submitted

    // Later, the form is submitted from what was kept: the same request the page itself would have made, and no
    // page is fetched for it.
    struct Sent {
        std::string action, from, body;
    };
    std::vector<Sent> sent;
    auto kept = ReleaseOffers::kept(5, forms);
    const auto result = kept.resolve(false, allowed, [&](const auto& action, const auto& source, const auto&, const auto& content) {
        sent.push_back({std::string(action), std::string(source), std::string(content)});
        return OfferResponse{302, "https://www.mediafire.com/file/abc/album.zip/file"};
    });
    assert(sent.size() == 1 && sent.at(0).from == page_url && sent.at(0).body == "id=5&type=1&source=1&download_link=Download");
    assert(result.at("offers").size() == 1 && result.at("error").is_null());
    assert(result.at("observation").is_null());   // the page was not read again: nothing new was seen of it

    // The same forms through a page read now give the same request.
    std::vector<Sent> fresh;
    ReleaseOffers now(5, doujin::discovery::ReleaseDocument{200, body, page_url, ""});
    (void)now.resolve(false, allowed, [&](const auto& action, const auto& source, const auto&, const auto& content) {
        fresh.push_back({std::string(action), std::string(source), std::string(content)});
        return OfferResponse{302, "https://www.mediafire.com/file/abc/album.zip/file"};
    });
    assert(fresh.size() == 1 && fresh.at(0).action == sent.at(0).action && fresh.at(0).from == sent.at(0).from &&
           fresh.at(0).body == sent.at(0).body);

    // Forms kept for another release, or no forms at all, are not submitted.
    bool refused = false;
    try {
        auto other = ReleaseOffers::kept(6, forms);
        (void)other.resolve(false, allowed, [&](const auto&...) { return OfferResponse{302, "https://www.mediafire.com/file/abc/album.zip/file"}; });
    } catch (const std::runtime_error&) {
        refused = true;
    }
    assert(refused);
    assert(!doujin::discovery::has_kept_forms(nlohmann::ordered_json::object(), 5));
    assert(!doujin::discovery::has_kept_forms({{"download_forms", nlohmann::ordered_json::array()}}, 5));
    // A list page's forms carry no address to submit to: they are not enough.
    assert(!doujin::discovery::has_kept_forms({{"download_forms", nlohmann::ordered_json::array({{{"id", "5"}, {"type", "1"}, {"source", "1"}}})}}, 5));
    assert(doujin::discovery::has_kept_forms({{"download_forms", forms}}, 5));
}
