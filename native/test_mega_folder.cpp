#include "mega_folder.hpp"
#include <openssl/evp.h>
#include <cassert>
#include <stdexcept>
#include <string>

namespace {
using doujin::mega::Key16;

template <class Fn> void bad(Fn fn) {
    try { fn(); } catch (const std::runtime_error&) { return; }
    throw std::runtime_error("Expected a MEGA folder input to be refused");
}

void aes(const Key16& key, std::string& blocks, bool chained, bool encrypt) {
    const unsigned char iv[16] = {};
    EVP_CIPHER_CTX* ctx = EVP_CIPHER_CTX_new();
    assert(ctx);
    assert(EVP_CipherInit_ex(ctx, chained ? EVP_aes_128_cbc() : EVP_aes_128_ecb(), nullptr, key.data(), iv, encrypt ? 1 : 0));
    assert(EVP_CIPHER_CTX_set_padding(ctx, 0));
    std::string out(blocks.size() + 16, '\0');
    int done = 0, extra = 0;
    assert(EVP_CipherUpdate(ctx, reinterpret_cast<unsigned char*>(out.data()), &done,
                            reinterpret_cast<const unsigned char*>(blocks.data()), static_cast<int>(blocks.size())));
    assert(EVP_CipherFinal_ex(ctx, reinterpret_cast<unsigned char*>(out.data()) + done, &extra));
    assert(static_cast<std::size_t>(done + extra) == blocks.size());
    EVP_CIPHER_CTX_free(ctx);
    blocks.assign(out.data(), blocks.size());
}

std::string b64(std::string_view bytes) {
    constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    std::string out;
    unsigned pending = 0, bits = 0;
    for (const char ch : bytes) {
        pending = (pending << 8) | static_cast<unsigned char>(ch);
        bits += 8;
        while (bits >= 6) {
            bits -= 6;
            out.push_back(alphabet[(pending >> bits) & 63]);
        }
    }
    if (bits) out.push_back(alphabet[(pending << (6 - bits)) & 63]);
    return out;
}

// A listing row as MEGA writes it: the node's key under the folder's key, its name under its own key.
std::string node(const Key16& folder, std::string_view handle, std::string_view parent, bool directory, std::string_view name,
                 unsigned size, unsigned char seed) {
    std::string raw(directory ? 16 : 32, '\0');
    for (std::size_t i = 0; i < raw.size(); ++i) raw[i] = static_cast<char>(seed + i * 7);
    Key16 own{};
    for (std::size_t i = 0; i < 16; ++i)
        own[i] = static_cast<unsigned char>(directory ? raw[i] : raw[i] ^ raw[i + 16]);
    std::string attributes = "MEGA{\"n\":\"" + std::string(name) + "\"}";
    attributes.resize((attributes.size() + 15) / 16 * 16, '\0');
    aes(own, attributes, true, true);
    std::string wrapped = raw;
    aes(folder, wrapped, false, true);
    return "{\"h\":\"" + std::string(handle) + "\",\"p\":\"" + std::string(parent) + "\",\"u\":\"owner\",\"t\":" +
           (directory ? "1" : "0") + ",\"a\":\"" + b64(attributes) + "\",\"k\":\"rootroot:" + b64(wrapped) + "\"" +
           (directory ? "" : ",\"s\":" + std::to_string(size)) + ",\"ts\":1}";
}
}  // namespace

int main() {
    using namespace doujin::mega;
    const auto decrypt = [](const Key16& key, std::string& blocks, bool chained) { aes(key, blocks, chained, false); };

    // The link: a handle of eight characters and a key of twenty-two; it may point at a folder or a file inside.
    const auto link = parse_folder_link("https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw");
    assert(link.handle == "FolderID" && link.key_text == "AAECAwQFBgcICQoLDA0ODw" && link.within.empty());
    for (unsigned i = 0; i < 16; ++i) assert(link.key[i] == i);
    assert(parse_folder_link("https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw/folder/SubSubID").within == "SubSubID");
    assert(parse_folder_link("https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw/file/FileFile").within == "FileFile");
    assert(parse_folder_link("https://mega.nz/#F!FolderID!AAECAwQFBgcICQoLDA0ODw").handle == "FolderID");
    assert(is_folder_link("https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw"));
    assert(!is_folder_link("https://mega.nz/file/PublicID#AAECAwQFBgcICQoLDA0ODxAREhMUFRYXGBkaGxwdHh8"));
    assert(!is_folder_link("https://example.com/folder/FolderID#AAECAwQFBgcICQoLDA0ODw"));
    bad([] { parse_folder_link("https://mega.nz/folder/FolderID"); });
    bad([] { parse_folder_link("https://mega.nz/folder/Short#AAECAwQFBgcICQoLDA0ODw"); });
    bad([] { parse_folder_link("https://mega.nz/folder/FolderID#tooshort"); });
    bad([] { parse_folder_link("http://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw"); });
    bad([] { parse_folder_link("https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw/other/FileFile"); });

    // One file of a folder has an address of its own, and what is asked of MEGA for the listing and for a file.
    assert(folder_file_address(link, "FileFile") == "https://mega.nz/folder/FolderID#AAECAwQFBgcICQoLDA0ODw/file/FileFile");
    assert(folder_listing_request() == R"([{"a":"f","c":1,"r":1}])");
    assert(folder_file_request("FileFile") == R"([{"a":"g","g":1,"n":"FileFile"}])");
    bad([] { folder_file_request("bad\"one"); });

    // The listing: files with their paths below the folder, sizes, and keys as a public file's link carries them.
    const std::string rows = node(link.key, "rootroot", "", true, "Album", 0, 1) + "," +
                             node(link.key, "fileAAAA", "rootroot", false, "01 First.flac", 1000, 20) + "," +
                             node(link.key, "SubSubID", "rootroot", true, "Disc 2", 0, 40) + "," +
                             node(link.key, "fileBBBB", "SubSubID", false, "01 Second.flac", 2000, 60) + "," +
                             node(link.key, "fileCCCC", "rootroot", false, "cover.jpg", 300, 80);
    const std::string body = "[{\"f\":[" + rows + "],\"sn\":\"x\"}]";
    const auto folder = parse_folder(body, link, decrypt);
    assert(folder.files.size() == 3 && folder.unreadable == 0);
    assert(folder.files[0].handle == "fileAAAA" && folder.files[0].path == "01 First.flac" && folder.files[0].size == 1000);
    assert(folder.files[1].handle == "fileBBBB" && folder.files[1].path == "Disc 2/01 Second.flac" && folder.files[1].size == 2000);
    assert(folder.files[2].path == "cover.jpg");
    for (unsigned i = 0; i < 32; ++i) assert(folder.files[0].key[i] == static_cast<unsigned char>(20 + i * 7));

    // A link that points inside: a folder gives what is below it, a file gives itself.
    auto inside = link;
    inside.within = "SubSubID";
    const auto below = parse_folder(body, inside, decrypt);
    assert(below.files.size() == 1 && below.files[0].path == "01 Second.flac");
    inside.within = "fileCCCC";
    const auto one = parse_folder(body, inside, decrypt);
    assert(one.files.size() == 1 && one.files[0].path == "cover.jpg");
    inside.within = "nowhere1";
    bad([&] { parse_folder(body, inside, decrypt); });

    // A file whose key or name cannot be read is counted and left out; the rest stand.
    auto wrong = link;
    wrong.key[3] ^= 0x55;
    const std::string mixed = "[{\"f\":[" + node(link.key, "rootroot", "", true, "Album", 0, 1) + "," +
                              node(wrong.key, "fileDDDD", "rootroot", false, "lost.flac", 5, 90) + "," +
                              node(link.key, "fileEEEE", "rootroot", false, "kept.flac", 6, 100) + "," +
                              node(link.key, "fileFFFF", "rootroot", false, "a/b.flac", 7, 110) + "]}]";
    const auto partly = parse_folder(mixed, link, decrypt);
    assert(partly.files.size() == 1 && partly.files[0].path == "kept.flac" && partly.unreadable == 2);

    // Refused: MEGA's error numbers, a reply that is not a listing, and a folder with a loop in it.
    bad([&] { parse_folder("-9", link, decrypt); });
    bad([&] { parse_folder("[-18]", link, decrypt); });
    bad([&] { parse_folder(R"([{"g":"x"}])", link, decrypt); });
    bad([&] { parse_folder(R"([{"f":"no"}])", link, decrypt); });
    const std::string loop = "[{\"f\":[" + node(link.key, "loopAAAA", "loopBBBB", true, "a", 0, 1) + "," +
                             node(link.key, "loopBBBB", "loopAAAA", true, "b", 0, 2) + "," +
                             node(link.key, "fileGGGG", "loopAAAA", false, "x.flac", 1, 3) + "]}]";
    bad([&] { parse_folder(loop, link, decrypt); });
}
