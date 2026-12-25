// Contract checks must remain active even in a release-mode fixture build.
#ifdef NDEBUG
#undef NDEBUG
#endif
#include "site_offers.hpp"
#ifdef _WIN32
#include "mediafire_http.hpp"
#endif

#include <cassert>
#include <iostream>

using doujin::discovery::OfferResponse;
using doujin::discovery::ReleaseOffers;

// Keep this small, explicit exit-code contract usable against historical source.
static int wire_contract() {
    using doujin::discovery::wire_http_url;
    using doujin::discovery::wire_request_target;
    const std::pair<std::string_view, std::string_view> cases[] = {
        {"https://example.test/?p=home&page=1", "https://example.test/?p=home&page=1"},
        {"https://example.test/a$&'()*+,;=:@!/?x=$&x=a+b&x=%2B",
         "https://example.test/a$&'()*+,;=:@!/?x=$&x=a+b&x=%2B"},
        {"https://example.test/a b?x=a b", "https://example.test/a%20b?x=a%20b"},
        {"https://example.test/a[]{}|^\x60<>\x22?x=[]{}|^\x60<>\x22",
         "https://example.test/a[]%7B%7D|^%60%3C%3E%22?x=[]{}|^\x60%3C%3E%22"},
        {"https://www.mediafire.com/file/k/2018.08.10+[CCCD-51~2]+%E3%81%A8.rar/file",
         "https://www.mediafire.com/file/k/2018.08.10+[CCCD-51~2]+%E3%81%A8.rar/file"},
        {"https://example.test/a%2f/%252F//?a=%2b&a=%2B&empty=&flag",
         "https://example.test/a%2f/%252F//?a=%2b&a=%2B&empty=&flag"},
        {"https://example.test/?", "https://example.test/?"},
        {"https://example.test?key=a&key=b#ignored", "https://example.test?key=a&key=b"},
        {"https://example.test/夜 Mix.rar?name=曲", "https://example.test/%E5%A4%9C%20Mix.rar?name=%E6%9B%B2"},
    };
    for (const auto& [input, expected] : cases) {
        try {
            const auto actual = wire_http_url(input);
            if (actual != expected || wire_http_url(actual) != actual) {
                std::cerr << "WIRE-CONTRACT mismatch: " << input << " -> " << actual << '\n';
                return 1;
            }
        } catch (const std::exception& e) {
            std::cerr << "WIRE-CONTRACT mismatch: " << input << ": " << e.what() << '\n';
            return 1;
        }
    }
    if (wire_request_target("https://example.test?key=a&key=b") != "/?key=a&key=b") {
        std::cerr << "WIRE-CONTRACT request target mismatch\n";
        return 1;
    }
    std::cout << "WIRE-CONTRACT PASS: " << std::size(cases) << " URL cases and request target\n";
    return 0;
}

// Cloudflare answers MediaFire's ?action=check page with a challenge (403) unless the request carries
// the headers a browser sends on navigation; our honest User-Agent is accepted with them.
static void navigation_contract() {
    const auto headers = [](std::string_view from, std::string_view to) { return doujin::navigation_request_headers(from, to); };
    const auto has = [](const std::string& block, std::string_view line) { return block.find(line) != std::string::npos; };
    const auto first = headers("", "https://doujinstyle.com/?p=search&result=x");
    assert(has(first, "Accept: text/html,application/xhtml+xml,application/xml;q=0.9,*/*;q=0.8\r\n"));
    assert(has(first, "Accept-Language: en-US,en;q=0.9,ja;q=0.8\r\n"));
    assert(has(first, "Sec-Fetch-Site: none\r\n"));
    assert(has(first, "Sec-Fetch-Mode: navigate\r\n") && has(first, "Sec-Fetch-Dest: document\r\n"));
    assert(has(first, "Sec-Fetch-User: ?1\r\n") && has(first, "Upgrade-Insecure-Requests: 1\r\n"));
    assert(has(headers("https://doujinstyle.com/?p=page&type=1&id=1", "https://doujinstyle.com/?p=page&type=1&id=2"),
               "Sec-Fetch-Site: same-origin\r\n"));
    assert(has(headers("https://doujinstyle.com/", "https://www.doujinstyle.com/"), "Sec-Fetch-Site: same-site\r\n"));
    assert(has(headers("https://doujinstyle.com/?p=page&type=1&id=26234", "https://www.mediafire.com/file/k/a.rar/file"),
               "Sec-Fetch-Site: cross-site\r\n"));
    std::cout << "NAVIGATION-CONTRACT PASS\n";
}

// The site's addresses are written and read in one place (site_links.hpp).
static void site_links() {
    using namespace doujin::discovery;
    using Kind = SiteLink::Kind;
    // Built.
    assert(release_url(17024) == "https://doujinstyle.com/?p=page&type=1&id=17024");
    assert(search_url("blanket", "C89 best of", 0) == "https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89+best+of&page=0");
    assert(search_url("tags", "J-Core", 2) == "https://doujinstyle.com/?p=search&source=1&type=tags&result=J-Core&page=2");
    assert(listing_url(0) == "https://doujinstyle.com/?p=home&page=0" && random_url() == "https://doujinstyle.com/?p=random");
    // Read, however the listener has it: with or without the scheme or "www.", with stray spaces.
    assert((read_link("https://doujinstyle.com/?p=page&type=1&id=17024") == SiteLink{Kind::release, 17024, {}, {}, 0, {}}));
    assert((read_link("  www.doujinstyle.com/?p=page&type=1&id=5 \r\n") == SiteLink{Kind::release, 5, {}, {}, 0, {}}));
    assert((read_link("http://doujinstyle.com/?p=page&id=5&type=1") == SiteLink{Kind::release, 5, {}, {}, 0, {}}));
    assert((read_link("https://doujinstyle.com/?p=search&source=1&type=blanket&result=C89+best%20of&page=3") ==
           (SiteLink{Kind::search, 0, "blanket", "C89 best of", 3, {}})));
    assert((read_link("doujinstyle.com/?p=search&type=tags&result=%E6%9D%B1%E6%96%B9") ==
           (SiteLink{Kind::search, 0, "tags", "\xe6\x9d\xb1\xe6\x96\xb9", 0, {}})));
    assert((read_link("https://doujinstyle.com/?p=random") == SiteLink{Kind::random, 0, {}, {}, 0, {}}));
    assert((read_link("https://doujinstyle.com/?p=home&page=1514") == SiteLink{Kind::listing, 0, {}, {}, 1514, {}}));
    assert((read_link("https://doujinstyle.com/") == SiteLink{Kind::listing, 0, {}, {}, 0, {}}));
    assert((read_link("doujinstyle.com") == SiteLink{Kind::listing, 0, {}, {}, 0, {}}));
    // Not the site's, or naming no releases.
    for (const auto* other : {"", "https://example.com/?p=page&type=1&id=5", "https://doujinstyle.com.evil.example/?p=random",
                              "https://doujinstyle.com/?p=guides", "https://doujinstyle.com/?p=page&type=2&id=5",
                              "https://doujinstyle.com/?p=page&type=1&id=x", "https://doujinstyle.com/?p=page&type=1",
                              "https://doujinstyle.com/?p=search&type=artist&result=a", "https://doujinstyle.com/?p=search&type=tags&result=",
                              "https://doujinstyle.com/?p=search&type=tags&result=%zz", "https://doujinstyle.com/?p=search&type=tags&result=a%2",
                              "https://doujinstyle.com/?p=home&page=-1", "ftp://doujinstyle.com/?p=random"})
        assert(!read_link(other));
    // What is read is written back as this module writes it.
    for (const auto* url : {"https://doujinstyle.com/?p=page&type=1&id=17024", "https://doujinstyle.com/?p=random",
                            "https://doujinstyle.com/?p=home&page=7",
                            "https://doujinstyle.com/?p=search&source=1&type=tags&result=J-Core&page=2"}) {
        const auto link = read_link(url);
        assert(link && link_url(*link) == url);
    }
    assert(form_decode("a+b%2Fc") == "a b/c" && !form_decode("%") && !form_decode("%4"));
}

int main(int argc, char** argv) {
    site_links();
    if (argc == 2 && std::string_view(argv[1]) == "--wire-contract") return wire_contract();
    if (argc == 1 && wire_contract() != 0) return 1;
    if (argc == 1) navigation_contract();
#ifdef _WIN32
    if (argc == 3 && std::string_view(argv[1]) == "--wire-url") {
        const std::string url = argv[2];
        const auto origin = url.substr(0, url.find('/', 7));
        if (!origin.starts_with("http://127.0.0.1:")) return 2;
        const auto loopback = [&](std::string_view target) { return target.starts_with(origin + '/'); };
        doujin::MediaFireHttp session;
        const auto result = session.catalog_document(url, doujin::catalog_html_limit, loopback);
        if (result.status != 200) return 3;
        std::cout << result.body << '\n';
        return 0;
    }
    if (argc == 2) {
        const std::string url = argv[1];
        const auto origin = url.substr(0, url.find('/', 7));
        if (!origin.starts_with("http://127.0.0.1:")) return 2;
        const auto loopback = [&](std::string_view target) { return target.starts_with(origin + '/'); };
        doujin::MediaFireHttp session;
        const auto document = session.catalog_document(url, doujin::catalog_html_limit, loopback);
        if (document.status != 200) return 3;
        ReleaseOffers release(25, document);
        const auto result = release.resolve(false, loopback, [&](const auto& action, const auto& source,
                                                               const auto& policy, const auto& body) {
            return session.catalog_post(action, source, policy, body);
        });
        std::cout << result.dump(-1, ' ', true) << '\n';
        return 0;
    }
#else
    (void)argc;
    (void)argv;
#endif
    // Native idle pagination agrees with the Python source implementation and
    // will not follow an off-origin or unobserved navigation destination.
    const std::string browse =
        R"(<meta name="referrer" content="origin"><div class="pageScroll">)"
        R"(<a href="?p=home&amp;page=7">7</a>)"
        R"(<a href="https://evil.invalid/?p=home&amp;page=9">evil</a>)"
        R"(<a href="?p=home&amp;page=6" rel="noreferrer">6</a>)"
        R"(<a href="?p=home&amp;page=5" referrerpolicy="same-origin">5</a>)"
        R"(<a href="?p=search&amp;page=4">search</a></div>)"
        R"(<a href="?p=home&amp;page=3">outside navigation</a>)";
    const auto links = doujin::discovery::browse_links(browse,
        "https://doujinstyle.com/?p=home&page=8", "strict-origin");
    assert(links.size() == 4);
    assert(links.at("8").at(1) == "origin");
    assert(links.at("7").at(0) == "https://doujinstyle.com/?p=home&page=7");
    assert(links.at("6").at(1) == "no-referrer");
    assert(links.at("5").at(1) == "same-origin");
    assert(!links.contains("9") && !links.contains("3") && !links.contains("4"));
    bool browse_bad_url = false;
    try {
        (void)doujin::discovery::browse_links(browse, "https://evil.invalid/?p=home&page=8", "");
    } catch (const std::runtime_error&) { browse_bad_url = true; }
    assert(browse_bad_url);

    const std::string page =
        R"(<mainbar><h2>Release</h2><form method="get" action="/ignored">)"
        R"(<input type="hidden" name="id" value="25"><input type="hidden" name="type" value="1">)"
        R"(<input type="hidden" name="source" value="3">)"
        R"(<button name="download_link" formaction="/selected" formmethod="post" value="夜 +&amp;">Link</button>)"
        R"(</form></mainbar>)";
    const std::string document = "https://doujinstyle.com/page?id=25";
    ReleaseOffers release(25, {200, page, document, "origin"});
    const auto allowed = doujin::discovery::site_url;
    unsigned posts = 0;
    const auto submit = [&](const auto& action, const auto& source, const auto& policy, const auto& body) {
        ++posts;
        assert(action == "https://doujinstyle.com/selected");
        assert(source == document && policy == "origin");
        assert(body == "id=25&type=1&source=3&download_link=%E5%A4%9C+%2B%26");
        return OfferResponse{302, "//www.mediafire.com/file/abc/夜 Mix.zip?x=%2B&name=曲"};
    };
    const auto rejected = [](auto action) {
        try {
            action();
            return false;
        } catch (const std::runtime_error&) {
            return true;
        }
    };
    assert(rejected([&] { release.submit(26, "3", allowed, submit); }));
    assert(rejected([&] { release.submit(25, "4", allowed, submit); }));
    assert(posts == 0);
    const auto target = release.submit(25, "3", allowed, submit);
    assert(target == "https://www.mediafire.com/file/abc/%E5%A4%9C%20Mix.zip?x=%2B&name=%E6%9B%B2");
    assert(rejected([&] { release.submit(25, "3", allowed, submit); }));
    assert(posts == 1);

    const auto normalize = [&](unsigned status, const std::string& location) {
        return doujin::discovery::offer_location(document, {status, location});
    };
    assert(normalize(307, "https://mega.nz/file/abcdefgh#some-key") ==
           "https://mega.nz/file/abcdefgh#some-key");
    assert(rejected([&] { normalize(403, "https://example.test/offer"); }));
    assert(rejected([&] { normalize(302, ""); }));
    assert(rejected([&] { normalize(302, "../tracking"); }));
    assert(rejected([&] { normalize(302, "https://user@other.test/"); }));
    assert(rejected([&] { normalize(302, "https://doujinstyle.com./other"); }));
    constexpr std::string_view encoded = "https://www.mediafire.com/file/fixture/Album+%5Brmz-015%EF%BC%8F6%5D.rar/file?action=check&dkey=one&r=504&dkey=two";
    assert(normalize(302, std::string(encoded)) == encoded);
    assert(doujin::discovery::wire_http_url(encoded) == encoded);
    assert(doujin::discovery::wire_request_target(encoded) ==
           "/file/fixture/Album+%5Brmz-015%EF%BC%8F6%5D.rar/file?action=check&dkey=one&r=504&dkey=two");
    assert(doujin::discovery::wire_http_location(encoded, "?q=%2f&dkey=a&dkey=b") ==
           "https://www.mediafire.com/file/fixture/Album+%5Brmz-015%EF%BC%8F6%5D.rar/file?q=%2f&dkey=a&dkey=b");
    assert(doujin::discovery::wire_http_location("https://doujinstyle.com/", "/?p=home&page=1") ==
           "https://doujinstyle.com/?p=home&page=1");
    assert(doujin::discovery::wire_http_location("https://example.test/a/b", "/a//") ==
           "https://example.test/a//");
    assert(doujin::discovery::wire_http_location("https://example.test/a/b", "/a/.") ==
           "https://example.test/a/");
    assert(doujin::discovery::wire_http_location(encoded, "../%252F/%2F/") ==
           "https://www.mediafire.com/file/fixture/%252F/%2F/");
    assert(doujin::discovery::wire_http_location("http://127.0.0.1:1234/start", "//127.0.0.1:1234/next/") ==
           "http://127.0.0.1:1234/next/");
    assert(doujin::discovery::wire_http_url("https://example.test/Album+［Ａ／Ｂ］.rar?x=a+b&x=%2B") ==
           "https://example.test/Album+%EF%BC%BB%EF%BC%A1%EF%BC%8F%EF%BC%A2%EF%BC%BD.rar?x=a+b&x=%2B");
    assert(rejected([&] { doujin::discovery::wire_http_url("https://example.test/%zz"); }));
    assert(rejected([&] { doujin::discovery::wire_http_url("https://user@example.test/a"); }));
    assert(rejected([&] { doujin::discovery::wire_http_url("https://example.test/a\\b"); }));
    assert(rejected([&] { doujin::discovery::wire_http_url("https://example.test/a\r\nb"); }));
    ReleaseOffers failed(25, {200, page, document, ""});
    assert(rejected([&] {
        failed.submit(25, "3", allowed, [](const auto&...) -> OfferResponse {
            throw std::runtime_error("simulated transport failure");
        });
    }));
    assert(rejected([&] { failed.submit(25, "3", allowed, submit); }));
    assert(posts == 1);
    ReleaseOffers diagnosed(25, {200, page, document, ""});
    const auto outcome = diagnosed.resolve(true, allowed, [](const auto&...) {
        return OfferResponse{302, "http://example.test/private?secret=xyz"};
    });
    const auto& diag = outcome.at("observation").at("offer_diagnostics").at(0);
    assert(diag.at("stage") == "redirect" && diag.at("http_status") == 302);
    assert(diag.at("redirect_shape") == "http" && diag.at("outcome") == "failed");
    assert(diag.dump().find("secret") == std::string::npos);
    ReleaseOffers accepted(25, {200, page, document, ""});
    const auto good = accepted.resolve(true, allowed, [](const auto&...) {
        return OfferResponse{302, "https://www.mediafire.com/file/abc/test.zip"};
    });
    assert(good.at("observation").at("offer_diagnostics").at(0).at("stage") == "resolved");
}
