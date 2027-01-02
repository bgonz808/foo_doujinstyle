#pragma once
// The members of an archive that only foobar2000's archive unpacker (foo_unpack) reads, as the player lists them
// and hands them to the worker, and what the catalog keeps for an archive listed that way.
#include "content_kind.hpp"
#include "descriptor.hpp"
#include "zip_inventory.hpp"
#include "third_party/json.hpp"

#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace doujin::unpacker_listing {

struct Member {
    std::string path;
    std::uint64_t size = 0;
};
inline constexpr std::size_t most_members = 10'000, longest_path = 1024;

// The address the archive unpacker is given for an archive at a link.
inline std::string address(std::string_view format, std::string_view link, std::string_view page) {
    const auto* named = content::archive_format_named(format);
    if (!named || named->member_places || (!link.starts_with("https://") && !link.starts_with("http://"))) return {};
    auto text = std::string(content::unpacker_address_prefix) + encode_hex(link);
    if (!page.empty()) text += "." + encode_hex(page);
    return text + std::string(named->outer_suffix);
}

// A member's name that a list may carry.
inline bool named(std::string_view path) {
    if (path.empty() || path.size() > longest_path) return false;
    for (const unsigned char ch : path)
        if (ch < 0x20) return false;
    return true;
}

// One "<size>\t<path>" a line.
inline std::string text(const std::vector<Member>& members) {
    std::string out;
    for (const auto& member : members) out += std::to_string(member.size) + '\t' + member.path + '\n';
    return out;
}
inline std::vector<Member> parse(std::string_view all) {
    std::vector<Member> members;
    while (!all.empty()) {
        const auto end = all.find('\n');
        if (end == all.npos) throw std::runtime_error("an archive listing ends in the middle of a line");
        const auto line = all.substr(0, end);
        all.remove_prefix(end + 1);
        const auto tab = line.find('\t');
        Member member;
        if (tab == line.npos || tab == 0) throw std::runtime_error("an archive listing line has no size");
        const auto parsed = std::from_chars(line.data(), line.data() + tab, member.size);
        if (parsed.ec != std::errc{} || parsed.ptr != line.data() + tab) throw std::runtime_error("an archive listing size is not a number");
        member.path = line.substr(tab + 1);
        if (!named(member.path)) throw std::runtime_error("an archive listing name is empty, too long or holds a control character");
        if (members.size() >= most_members) throw std::runtime_error("an archive listing is too long");
        members.push_back(std::move(member));
    }
    return members;
}

// What the catalog keeps for an archive listed this way. Its audio is read when it is played: the start of a member
// cannot be read without unpacking it.
inline nlohmann::ordered_json archive(std::string_view format, std::uint64_t archive_bytes, const std::vector<Member>& members) {
    const auto* named = content::archive_format_named(format);
    if (!named || named->member_places) throw std::runtime_error("only an archive the archive unpacker alone reads is listed by it");
    auto records = nlohmann::ordered_json::array();
    for (const auto& member : members)
        records.push_back({{"filename", member.path}, {"compress_size", member.size}, {"file_size", member.size}, {"CRC", 0},
                           {"header_offset", 0}, {"compress_type", 0}, {"flag_bits", 0}, {"encoding", "utf-8"}});
    const auto projected = zip_inventory::project(records);
    nlohmann::ordered_json result{{"format", std::string(format)}, {"archive_bytes", archive_bytes}, {"listed_by", "foo_unpack"}};
    for (const auto* key : {"members", "audio_members", "audio", "inventory", "member_types", "unknown_suffixes", "artwork"})
        result[key] = projected.at(key);
    result["audio_probes"] = nlohmann::ordered_json::object();
    for (const auto& member : projected.at("inventory"))
        if (member.value("kind", std::string()) == "audio_candidate")
            result["audio_probes"][member.at("path").get<std::string>()] = {{"prefix_status", "read when played"}};
    result["header_probe_pass_complete"] = true;
    return result;
}

}  // namespace doujin::unpacker_listing
