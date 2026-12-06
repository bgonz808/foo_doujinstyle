// MEGA ranges longer than one decryption call are decrypted in pieces, each at its own offset.
#include "mega_public.hpp"
#include <cassert>
#include <string>
#include "units.hpp"

int main() {
    doujin::MegaLink link{};
    for (std::size_t i = 0; i < link.key.size(); ++i) link.key[i] = static_cast<unsigned char>(i * 37 + 5);
    // A stand-in block transform: what matters is that every byte meets its own counter block.
    const auto transform = [](std::string& blocks) {
        for (std::size_t i = 0; i < blocks.size(); ++i)
            blocks[i] = static_cast<char>(static_cast<unsigned char>(blocks[i]) * 31u + i % 16u + 7u);  // NOLINT(bugprone-implicit-widening-of-multiplication-result): truncated to a byte
    };
    const std::size_t size = 5 * 1024 * 1024 + 123;
    std::string clear(size, '\0');
    for (std::size_t i = 0; i < size; ++i) clear[i] = static_cast<char>((i * 107 + 11) & 255);

    std::string encrypted = clear;
    doujin::mega::decrypt_pieces(link, 7, encrypted, transform);  // counter mode: the same step encrypts
    assert(encrypted != clear);

    // Any slice of it decrypts on its own at its offset.
    for (const std::size_t first : {std::size_t{0}, std::size_t{1}, std::size_t{2097151}, std::size_t{2097152},
                                    std::size_t{3145733}}) {
        auto slice = encrypted.substr(first, doujin::mib(1));
        doujin::mega::decrypt_range(link, 7 + first, slice, transform);
        assert(slice == clear.substr(first, slice.size()));
    }
    // The whole range decrypts in one call, whatever the piece size.
    auto whole = encrypted;
    doujin::mega::decrypt_pieces(link, 7, whole, transform);
    assert(whole == clear);
    auto small = encrypted;
    doujin::mega::decrypt_pieces(link, 7, small, transform, 1000);
    assert(small == clear);
}
