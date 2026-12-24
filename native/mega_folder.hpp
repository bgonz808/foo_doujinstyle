#pragma once

#include "mega_public.hpp"

#include <map>
#include <vector>

// A MEGA folder link, and the files its listing names. AES comes from a vetted provider, never from here.
namespace doujin::mega {

using Key16 = std::array<unsigned char, 16>;

struct FolderLink {
    std::string handle;
    Key16 key{};
    std::string key_text;  // as the link wrote it
    std::string within;    // a folder or a file inside it the link points at; empty: the whole folder
};

struct FolderFile {
    std::string handle;
    std::string path;  // below the folder the link points at, '/' between names
    std::uint64_t size = 0;
    std::array<unsigned char, 32> key{};  // as a public file's link carries it
};

struct Folder {
    std::vector<FolderFile> files;  // in the listing's order
    std::size_t unreadable = 0;     // files whose key or name could not be read
};

inline constexpr std::size_t folder_reply_limit = 8'388'608, folder_node_limit = 20'000, folder_depth_limit = 32;

namespace folder_detail {
inline constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
inline bool handle(std::string_view text) { return text.size() == 8 && text.find_first_not_of(alphabet) == text.npos; }
}  // namespace folder_detail

inline FolderLink parse_folder_link(std::string_view url) {
    const auto hash = url.find('#');
    if (hash == url.npos) throw std::runtime_error("MEGA folder link is missing its key");
    const auto share = url.substr(0, hash);
    validate_url(share);
    const auto slash = share.find('/', 8);
    const auto origin = share.substr(0, slash);
    if (origin != "https://mega.nz" && origin != "https://www.mega.nz" && origin != "https://mega.co.nz" &&
        origin != "https://www.mega.co.nz")
        throw std::runtime_error("Expected an HTTPS MEGA folder link");
    auto path = slash == share.npos ? std::string_view{} : share.substr(slash);
    auto rest = url.substr(hash + 1);
    FolderLink link;
    if (path.starts_with("/folder/")) {
        path.remove_prefix(8);
        if (path.ends_with('/')) path.remove_suffix(1);
        link.handle = path;
    } else if (path == "/" && rest.starts_with("F!") && rest.size() > 11 && rest[10] == '!') {
        link.handle = rest.substr(2, 8);
        rest.remove_prefix(11);
    }
    const auto inside = rest.find('/');
    link.key_text = rest.substr(0, inside);
    if (inside != rest.npos) {
        const auto tail = rest.substr(inside);
        if (tail.starts_with("/folder/")) link.within = tail.substr(8);
        else if (tail.starts_with("/file/")) link.within = tail.substr(6);
        if (!folder_detail::handle(link.within)) throw std::runtime_error("Expected a folder or a file inside the MEGA folder");
    }
    if (!folder_detail::handle(link.handle) || link.key_text.size() != 22)
        throw std::runtime_error("Expected a MEGA folder with a valid folder key");
    const auto key = base64url_decode(link.key_text, 16);
    if (key.size() != 16) throw std::runtime_error("Expected a MEGA folder with a valid folder key");
    std::copy(key.begin(), key.end(), link.key.begin());
    return link;
}

inline bool is_folder_link(std::string_view url) {
    try {
        (void)parse_folder_link(url);
        return true;
    } catch (const std::runtime_error&) {
        return false;
    }
}

// One file of a folder, as MEGA's own pages address it.
inline std::string folder_file_address(const FolderLink& link, std::string_view file) {
    if (!folder_detail::handle(file)) throw std::runtime_error("Invalid MEGA file handle");
    return "https://mega.nz/folder/" + link.handle + "#" + link.key_text + "/file/" + std::string(file);
}

// Both are posted to MEGA's API with the folder's handle as the request's `n`.
inline std::string folder_listing_request() { return R"([{"a":"f","c":1,"r":1}])"; }
inline std::string folder_file_request(std::string_view file) {
    if (!folder_detail::handle(file)) throw std::runtime_error("Invalid MEGA file handle");
    return R"([{"a":"g","g":1,"n":")" + std::string(file) + R"("}])";
}

// The folder's files as inventory records (zip_inventory::project): each a whole file at its own address, with its key.
inline nlohmann::ordered_json folder_records(const Folder& folder, const FolderLink& link) {
    auto records = nlohmann::ordered_json::array();
    for (const auto& file : folder.files) {
        std::string key;
        unsigned pending = 0, bits = 0;
        for (const auto byte : file.key) {
            pending = (pending << 8) | byte;
            bits += 8;
            while (bits >= 6) {
                bits -= 6;
                key.push_back(folder_detail::alphabet[(pending >> bits) & 63]);
            }
        }
        if (bits) key.push_back(folder_detail::alphabet[(pending << (6 - bits)) & 63]);
        records.push_back({{"filename", file.path}, {"compress_size", file.size}, {"file_size", file.size}, {"CRC", 0},
                           {"header_offset", 0}, {"compress_type", 0}, {"flag_bits", 0}, {"encoding", "utf-8"},
                           {"address", folder_file_address(link, file.handle)}, {"key", std::move(key)}});
    }
    return records;
}

// `decrypt(key, blocks, chained)` decrypts a multiple of 16 bytes in place with AES-128: ECB, or CBC from a zero IV.
template <class Decrypt> Folder parse_folder(std::string_view body, const FolderLink& link, Decrypt&& decrypt) {
    if (body.empty() || body.size() > folder_reply_limit || body.find('\0') != body.npos)
        throw std::runtime_error("MEGA folder listing exceeds its bound or contains NUL");
    limit_json_depth(body, 64);
    auto reply = nlohmann::json::parse(body, nullptr, false);
    if (reply.is_discarded()) throw std::runtime_error("Invalid MEGA folder listing");
    if (reply.is_array()) {
        if (reply.size() != 1) throw std::runtime_error("Invalid MEGA folder listing result count");
        reply = std::move(reply[0]);
    }
    if (reply.is_number_integer()) {
        const auto error = reply.get<std::int64_t>();
        if (error == -9) throw std::runtime_error("MEGA folder is unavailable");
        if (error == -16) throw std::runtime_error("MEGA folder is blocked");
        if (error == -18) throw std::runtime_error("MEGA folder temporarily unavailable");
        throw std::runtime_error("MEGA folder API error");
    }
    if (!reply.is_object() || !reply.contains("f") || !reply["f"].is_array())
        throw std::runtime_error("MEGA reply is not a folder listing");
    const auto& rows = reply["f"];
    if (rows.size() > folder_node_limit) throw std::runtime_error("MEGA folder lists too many entries");

    struct Node {
        std::string parent, name;
        bool directory = false, readable = false;
    };
    std::map<std::string, Node, std::less<>> nodes;
    std::vector<std::pair<std::string, FolderFile>> files;  // parent, file (path: its own name for now)
    Folder out;
    const auto text = [](const nlohmann::json& row, const char* field) {
        return row.contains(field) && row[field].is_string() ? row[field].get<std::string>() : std::string();
    };
    for (const auto& row : rows) {
        if (!row.is_object() || !row.contains("t") || !row["t"].is_number_integer()) continue;
        const auto type = row["t"].get<std::int64_t>();
        if (type != 0 && type != 1) continue;
        const auto handle = text(row, "h");
        if (!folder_detail::handle(handle)) continue;
        Node node{text(row, "p"), {}, type == 1, false};
        FolderFile file{handle, {}, 0, {}};
        try {
            // "owner:key", or several such divided by '/': the first of the right length is taken.
            const auto keys = text(row, "k");
            std::string raw;
            for (std::size_t at = 0; at < keys.size() && raw.empty();) {
                const auto end = std::min(keys.find('/', at), keys.size());
                const auto pair = std::string_view(keys).substr(at, end - at);
                if (const auto colon = pair.find(':'); colon != pair.npos) {
                    auto candidate = base64url_decode(pair.substr(colon + 1), 32);
                    if (candidate.size() == (node.directory ? 16U : 32U)) raw = std::move(candidate);
                }
                at = end + 1;
            }
            if (raw.empty()) throw std::runtime_error("MEGA folder entry has no usable key");
            decrypt(link.key, raw, false);
            Key16 own{};
            for (std::size_t i = 0; i < 16; ++i)
                own[i] = static_cast<unsigned char>(node.directory ? raw[i] : raw[i] ^ raw[i + 16]);
            auto attributes = base64url_decode(text(row, "a"));
            if (attributes.size() % 16) throw std::runtime_error("Invalid MEGA folder entry attributes");
            decrypt(own, attributes, true);
            node.name = file_name_from_attributes(attributes);
            if (node.name.find_first_of("/\\") != node.name.npos || node.name == "." || node.name == "..")
                throw std::runtime_error("MEGA folder entry name is not one name");
            node.readable = true;
            if (!node.directory) {
                if (!row.contains("s") || !row["s"].is_number_unsigned()) throw std::runtime_error("MEGA file has no size");
                file.size = row["s"].get<std::uint64_t>();
                std::copy(raw.begin(), raw.end(), file.key.begin());
            }
        } catch (const std::runtime_error&) {
            node.readable = false;
        }
        if (!node.directory) {
            if (node.readable) {
                file.path = node.name;
                files.emplace_back(node.parent, std::move(file));
            } else {
                // Counted below only when it lies inside what the link points at.
                files.emplace_back(node.parent, FolderFile{handle, {}, 0, {}});
            }
        }
        nodes.emplace(handle, std::move(node));
    }

    // The folder the link points at: the one named, or the one whose parent is not listed.
    std::string top = link.within;
    if (top.empty()) {
        for (const auto& [handle, node] : nodes)
            if (node.directory && !nodes.contains(node.parent)) {
                top = handle;
                break;
            }
    }
    const auto found = nodes.find(top);
    if (found == nodes.end()) throw std::runtime_error("MEGA folder listing has no such entry");
    const bool one_file = !found->second.directory;

    for (auto& [parent, file] : files) {
        if (one_file) {
            if (file.handle != top) continue;
        } else {
            // Walk up to the top; a file outside it, or below an unreadable folder, is not this folder's.
            std::string prefix;
            auto at = parent;
            bool inside = false, named = true;
            for (std::size_t depth = 0; depth <= folder_depth_limit; ++depth) {
                if (at == top) {
                    inside = true;
                    break;
                }
                const auto up = nodes.find(at);
                if (up == nodes.end() || !up->second.directory) break;
                if (depth == folder_depth_limit) throw std::runtime_error("MEGA folder is nested too deeply");
                named = named && up->second.readable;
                prefix.insert(0, "/");
                prefix.insert(0, up->second.name);
                at = up->second.parent;
            }
            if (!inside) continue;
            if (!named || file.path.empty()) {
                ++out.unreadable;
                continue;
            }
            file.path = prefix + file.path;
        }
        if (file.path.empty()) {
            ++out.unreadable;
            continue;
        }
        out.files.push_back(std::move(file));
    }
    return out;
}

}  // namespace doujin::mega
