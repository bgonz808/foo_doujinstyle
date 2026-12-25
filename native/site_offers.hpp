#pragma once

#include "hosts.hpp"
#include "site_discovery.hpp"

namespace doujin::discovery {
struct ReleaseDocument {
    unsigned status;
    std::string body, url, policy;
};

// provenance: status, wire_bytes, elapsed_us, protocol when measured; absent keys are unknown.
struct PageFetch {
    std::string body, policy;
    nlohmann::ordered_json provenance = nlohmann::ordered_json::object();
};

struct OfferResponse {
    unsigned status;
    std::string location;
};

inline std::string percent_encode(std::string_view value, std::string_view reserved = {}, bool form = false) {
    return url_encode(value, reserved, form);
}

// Preserve the wire spelling of URI path/query data. Do not run decoded
// filenames, Unicode normalization or form decoding over an HTTP target.
inline std::string wire_http_url(std::string_view url) {
    const auto scheme_end = url.find("://");
    if (scheme_end == url.npos) throw std::runtime_error("Missing HTTP URL scheme");
    auto scheme = lower_ascii(std::string(url.substr(0, scheme_end)));
    if (scheme != "http" && scheme != "https") throw std::runtime_error("Unexpected HTTP URL scheme");
    const auto first = url.find_first_of("/?#", scheme_end + 3);
    const auto authority = scheme + "://" + std::string(url.substr(scheme_end + 3, first - (scheme_end + 3)));
    validate_url(authority);
    // Reject raw control and backslash ambiguity rather than hiding it behind escaping.
    for (const unsigned char c : url)
        if (c < 32 || c == 127 || c == '\\') throw std::runtime_error("Invalid HTTP URL character");
    const auto fragment = url.find('#', scheme_end + 3);
    const auto suffix = first == url.npos || first == fragment ? std::string_view{} :
        url.substr(first, fragment == url.npos ? url.npos : fragment - first);
    for (std::size_t i=0; i<suffix.size(); ++i) {
        if (suffix[i] != '%') continue;
        constexpr std::string_view digits = "0123456789abcdefABCDEF";
        if (i+2 >= suffix.size() || digits.find(suffix[i+1]) == digits.npos || digits.find(suffix[i+2]) == digits.npos)
            throw std::runtime_error("Malformed HTTP URL percent escape");
        i += 2;
    }
    const auto q = suffix.find('?');
    // Characters a browser sends raw (WHATWG URL): servers match the spelling they issued.
    constexpr std::string_view path_chars = "/%:@!" "$" "&'()*+,;=[]|^";
    constexpr std::string_view query_chars = "/%:@!" "$" "&'()*+,;=?[]|^{}`";
    auto out = authority + percent_encode(suffix.substr(0,q), path_chars);
    if (q != suffix.npos) out += '?' + percent_encode(suffix.substr(q+1), query_chars);
    validate_url(out);
    return out;
}

inline std::string wire_http_location(std::string_view base, std::string_view location) {
    return wire_http_url(resolve_url(base, location));
}

inline std::string wire_request_target(std::string_view url) {
    validate_url(url);
    const auto start = url.find_first_of("/?", url.find("://")+3);
    if (start == url.npos) return "/";
    return (url[start]=='?' ? "/" : "") + std::string(url.substr(start));
}

inline std::string offer_location(const std::string& action, const OfferResponse& response) {
    if (response.status < 200 || response.status >= 400)
        throw std::runtime_error("DoujinStyle offer returned HTTP " + std::to_string(response.status));
    if (response.location.empty())
        throw std::runtime_error("The download form did not return a host redirect");
    auto target = resolve_url(action, response.location);
    // A link to a host we read, written as plain http (older releases), is the same address over https. Nothing
    // is asked for over plain http.
    if (lower_ascii(target.substr(0, 7)) == "http://") {
        const auto named = lower_ascii(target.substr(7, target.find_first_of("/?#", 7) - 7));
        if (hosts::https_only_name(named)) target.insert(4, "s");
    }
    if (lower_ascii(target.substr(0, 8)) != "https://")
        throw std::runtime_error("Unexpected download offer destination");
    target.replace(0, 5, "https");
    const auto end = target.find_first_of("/?#", 8);
    const auto authority = target.substr(0, end);
    validate_url(authority);
    const auto host = lower_ascii(target.substr(8, end == target.npos ? end : end - 8));
    const auto name = std::string_view(host).substr(0, host.find(':'));
    if (name == "doujinstyle.com" || name == "www.doujinstyle.com" ||
        name == "doujinstyle.com." || name == "www.doujinstyle.com.")
        throw std::runtime_error("Unexpected download offer destination");
    auto result = wire_http_url(target);
    const auto fragment = target.find('#', end);
    if (fragment != target.npos && fragment + 1 != target.size())
        result += '#' + percent_encode(std::string_view(target).substr(fragment + 1), "/%:@!$&'()*+,;=?");
    if (result.size() > 8192) throw std::runtime_error("Download offer URL exceeds its byte limit");
    return result;
}

inline std::string offer_host(std::string_view url) {
    const auto tail = url.substr(8);
    const auto authority = tail.substr(0, tail.find_first_of("/?#"));
    if (authority.starts_with('[')) {
        const auto close = authority.find(']');
        if (close == authority.npos || close == 1) throw std::runtime_error("Invalid download offer host");
        return lower_ascii(std::string(authority.substr(1, close - 1)));
    }
    const auto host = authority.substr(0, authority.find(':'));
    if (host.empty()) throw std::runtime_error("Invalid download offer host");
    return lower_ascii(std::string(host));
}

inline std::string decode_offer_filename(std::string_view segment) {
    std::string result;
    for (std::size_t i = 0; i < segment.size(); ++i) {
        if (segment[i] == '%' && segment.size() - i >= 3) {
            unsigned value = 0;
            const auto* first = segment.data() + i + 1;
            const auto hex = std::from_chars(first, first + 2, value, 16);
            if (hex.ec == std::errc{} && hex.ptr == first + 2) {
                result += static_cast<char>(value);
                i += 2;
                continue;
            }
        }
        result += segment[i];
    }
    return result;
}

inline nlohmann::ordered_json describe_offer(std::string_view url) {
    nlohmann::ordered_json offer{{"host", offer_host(url)}, {"filename", nullptr}, {"format_hint", nullptr}};
    const auto first = url.find_first_of("/?#", 8);
    if (first == url.npos || url[first] != '/') return offer;
    auto path = url.substr(first, url.find_first_of("?#", first) - first);
    while (!path.empty()) {
        const auto slash = path.rfind('/');
        auto name = decode_offer_filename(path.substr(slash == path.npos ? 0 : slash + 1));
        std::string_view leaf(name);
        while (!leaf.empty()) {
            const auto last = leaf.find_last_not_of('/');
            if (last == leaf.npos) break;
            leaf = leaf.substr(0, last + 1);
            const auto split = leaf.rfind('/');
            const auto component = leaf.substr(split == leaf.npos ? 0 : split + 1);
            if (component != ".") {
                const auto dot = component.rfind('.');
                if (dot != component.npos && dot > 0) {
                    const auto extension = lower_ascii(std::string(component.substr(dot + 1)));
                    if (html_token("zip rar 7z gz", extension)) {
                        // Python unquote replaces invalid UTF-8 in path segments.
                        offer["filename"] = nlohmann::ordered_json::parse(nlohmann::ordered_json(name).dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace));
                        offer["format_hint"] = extension;
                        return offer;
                    }
                }
                break;
            }
            leaf = split == leaf.npos ? std::string_view{} : leaf.substr(0, split);
        }
        if (slash == path.npos) break;
        path = path.substr(0, slash);
    }
    return offer;
}

// What is posted for a download form.
// The layout of 2026 names the action in a `do` field; the earlier one in its button's value.
inline std::string offer_content(const nlohmann::ordered_json& form) {
    std::string content;
    for (const char* field : {"do", "id", "type", "source"}) {
        if (!form.contains(field)) continue;
        if (!content.empty()) content += '&';
        content += field;
        content += '=';
        content += percent_encode(form.at(field).get_ref<const std::string&>(), {}, true);
    }
    if (!form.contains("do"))
        content += "&download_link=" + percent_encode(form.at("button_value").get_ref<const std::string&>(), {}, true);
    return content;
}

inline bool inspectable_offer(std::string_view url, const nlohmann::ordered_json& offer) {
    const std::string_view host(offer.at("host").get_ref<const std::string&>());
    const auto last = host.find_last_not_of('.');
    const auto family_host = last == host.npos ? std::string_view{} : host.substr(0, last + 1);
    const auto is_family = [family_host](std::string_view domain) {
        return family_host == domain || (family_host.ends_with(domain) && family_host.size() > domain.size() &&
            family_host[family_host.size() - domain.size() - 1] == '.');
    };
    if (is_family("mediafire.com")) return host == family_host;
    if (is_family("mega.nz") || is_family("mega.co.nz")) return hosts::readable("mega.nz", url);
    return !is_family("drive.google.com") && !is_family("drive.usercontent.google.com") &&
        !offer.at("format_hint").is_null();
}

class ReleaseOffers {
public:
    ReleaseOffers(std::int64_t id, const ReleaseDocument& document)
        : page(detail(document.body, id, document.url, document.policy)), id_(id) {}

    template<typename Allowed, typename Post>
    std::string submit(std::int64_t id, std::string_view slot, Allowed allowed, Post post, nlohmann::ordered_json* diagnostic = nullptr) {
        if (diagnostic) (*diagnostic)["stage"] = "form-validation";
        const auto& forms = page.at("forms");
        if (id != id_ || next_ == forms.size() || forms[next_].value("source", "0") != slot)
            throw std::runtime_error("No pending DoujinStyle download form for this release and slot");
        // Consume before sending. A timeout after submission must never replay this form.
        const nlohmann::ordered_json& form = forms[next_++];
        const auto& action = form.at("action").get_ref<const std::string&>();
        const auto& source = form.at("document_url").get_ref<const std::string&>();
        const auto& policy = form.at("referrer_policy").get_ref<const std::string&>();
        if (!allowed(action) || form.at("method") != "post" ||
            navigation_referrer(action, action, "origin") != navigation_referrer(source, source, "origin"))
            throw std::runtime_error("Unexpected DoujinStyle download form destination or method");
        const auto content = offer_content(form);
        if (diagnostic) (*diagnostic)["stage"] = "post";
        const auto response = post(action, source, policy, content);
        if (diagnostic) {
            (*diagnostic)["stage"] = "redirect";
            (*diagnostic)["http_status"] = response.status;
            const auto& loc = response.location;
            const auto prefix = lower_ascii(loc.substr(0, 8));
            std::string shape = loc.empty() ? "absent" : prefix.starts_with("https://") ? "https" :
                prefix.starts_with("http://") ? "http" : loc.starts_with("//") ? "scheme-relative" :
                loc.find(':') == loc.npos ? "relative" : "other-scheme-or-invalid";
            (*diagnostic)["redirect_shape"] = shape;
            if (!loc.empty()) {
                try {
                    const auto resolved = resolve_url(action, loc);
                    (*diagnostic)["same_site"] = discovery::site_url(resolved);
                } catch (const std::runtime_error&) {
                    (*diagnostic)["same_site"] = nullptr;
                }
            }
        }
        const auto result = offer_location(action, response);
        if (diagnostic) (*diagnostic)["stage"] = "resolved";
        return result;
    }

    template<typename Allowed, typename Post>
    nlohmann::ordered_json resolve(bool all_forms, Allowed allowed, Post post) {
        const auto& forms = page.at("forms");
        // Forms kept from an earlier read of the page: the page is not read again, so nothing new is seen of it.
        auto observation = page.at("row");
        if (observation.is_object()) observation["download_forms"] = forms;
        auto offers = nlohmann::ordered_json::array();
        auto diagnostics = nlohmann::ordered_json::array();
        nlohmann::ordered_json error;
        bool answered = !forms.empty();  // the site answered every form submitted, whatever was made of the answer
        if (forms.empty()) error = "No download offer was found";
        for (std::size_t index = 0; index < forms.size(); ++index) {
            const auto slot = forms[index].value("source", "0");
            const auto number = integer(slot).value();  // NOLINT(bugprone-unchecked-optional-access): slot validated when parsed
            const auto source = number == 0 ? "doujinstyle" : "doujinstyle:" + std::to_string(number);
            nlohmann::ordered_json diagnostic{{"slot",number},{"stage","form-validation"},{"outcome","failed"}};
            try {
                auto url = submit(id_, slot, allowed, post, &diagnostic);
                auto offer = describe_offer(url);
                const bool stop = !all_forms && index == 0 && inspectable_offer(url, offer);
                offers.push_back(nlohmann::ordered_json::array({source, std::move(offer), std::move(url)}));
                diagnostic["outcome"] = "resolved";
                diagnostics.push_back(diagnostic);
                if (stop) break;
            } catch (const std::runtime_error& failure) {
                if (!diagnostic.value("http_status", nlohmann::ordered_json()).is_number_integer()) answered = false;
                diagnostics.push_back(diagnostic);
                const std::string_view reason(failure.what());
                // A policy/service stop takes precedence over any earlier form failure.
                if (reason.find("HTTP 401") != reason.npos || reason.find("HTTP 403") != reason.npos ||
                    reason.find("HTTP 429") != reason.npos || reason.find("HTTP 503") != reason.npos) {
                    error = failure.what();
                    break;
                }
                if (error.is_null()) error = failure.what();
            }
        }
        if (observation.is_object()) observation["offer_diagnostics"] = std::move(diagnostics);
        return {{"observation", std::move(observation)}, {"offers", std::move(offers)}, {"error", std::move(error)},
                {"answered", answered}};
    }

    const nlohmann::ordered_json page;

    // The release's forms as an earlier read of its page kept them (page_read): they are submitted as the page
    // would have submitted them, and no page is fetched.
    static ReleaseOffers kept(std::int64_t id, const nlohmann::ordered_json& forms) {
        if (!forms.is_array() || forms.empty()) throw std::runtime_error("No kept DoujinStyle download form for this release");
        for (const auto& form : forms)
            if (!form.is_object() || form.value("id", std::string{}) != std::to_string(id))
                throw std::runtime_error("Kept DoujinStyle download form belongs to another release");
        return ReleaseOffers(id, nlohmann::ordered_json{{"row", nullptr}, {"forms", forms}}, 0);
    }

private:
    ReleaseOffers(std::int64_t id, nlohmann::ordered_json held, int) : page(std::move(held)), id_(id) {}
    std::int64_t id_;
    std::size_t next_ = 0;
};

// A release's page read without submitting anything: its details, with its download forms as they stand on the page,
// in the shape a lookup's result has.
inline nlohmann::ordered_json page_read(std::int64_t id, const ReleaseDocument& document) {
    auto read = detail(document.body, id, document.url, document.policy);
    auto observation = std::move(read.at("row"));
    observation["download_forms"] = std::move(read.at("forms"));
    return {{"observation", std::move(observation)}, {"offers", nlohmann::ordered_json::array()}, {"error", nullptr}};
}

// True when what is known of a release holds forms that can be submitted as they are: read from its own page, which
// gives where and how to submit them. A list page's forms name the release and the slot only.
// True when what is kept of a release's last lookup shows the site answered every form submitted then. A mark
// left against submitting again is then no unknown: the submission arrived, whatever was made of its answer.
inline bool forms_answered(const nlohmann::ordered_json& listing) {
    const auto steps = listing.is_object() ? listing.value("offer_diagnostics", nlohmann::ordered_json()) : nlohmann::ordered_json();
    if (!steps.is_array() || steps.empty()) return false;
    for (const auto& step : steps)
        if (!step.is_object() || !step.value("http_status", nlohmann::ordered_json()).is_number_integer()) return false;
    return true;
}
inline bool has_kept_forms(const nlohmann::ordered_json& listing, std::int64_t id) {
    const auto forms = listing.is_object() ? listing.value("download_forms", nlohmann::ordered_json()) : nlohmann::ordered_json();
    if (!forms.is_array() || forms.empty()) return false;
    for (const auto& form : forms) {
        if (!form.is_object() || form.value("id", std::string{}) != std::to_string(id)) return false;
        for (const char* needed : {"action", "document_url", "method", "button_value", "referrer_policy"})
            if (!form.contains(needed) || !form.at(needed).is_string()) return false;
    }
    return true;
}
}
