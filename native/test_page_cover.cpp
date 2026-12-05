// The release page's own cover (owner, 2026-12-05: "the 400 pixel artwork inside of the release
// page looks better than the 240 pixel one"). Each release page embeds its cover as a base64 data
// URI - about 400 px, quality 75, 19-43 KB in the six sampled - better than the 240 px /thumbs/ file
// and free whenever indexing reads the page. page_cover() takes it as it is: the first embedded
// JPEG or PNG, decoded, checked by its magic bytes, bounded only against hostile sizes.
#include "page_cover.hpp"
#include <cassert>
#include <string>

int main() {
    using doujin::page_cover::cover;
    // "/9j/" is base64 for FF D8 FF (a JPEG); "iVBORw0KGgo" for the PNG signature.
    const std::string jpeg_page = "<html><a href=\"./covers/31077.jpg\"><img src=\"data:image/jpeg;base64,/9j/4AAQSkZJRg==\"></a>";
    const auto jpeg = cover(jpeg_page);
    assert(jpeg && jpeg->size() == 10 && static_cast<unsigned char>((*jpeg)[0]) == 0xff &&
           static_cast<unsigned char>((*jpeg)[1]) == 0xd8 && (*jpeg).substr(6, 4) == "JFIF");
    const auto png = cover("x <img src='data:image/png;base64,iVBORw0KGgoAAAAN'> y");
    assert(png && png->starts_with("\x89PNG\r\n\x1a\n"));
    // Whitespace inside the encoded text (wrapped pages) is skipped.
    assert(cover("<img src=\"data:image/jpeg;base64,/9j/\n4AAQ SkZJRg==\">") == jpeg);

    assert(!cover("<html>no embedded image</html>"));
    assert(!cover("<img src=\"data:image/jpeg;base64,AAAA\">"));         // not a JPEG inside
    assert(!cover("<img src=\"data:image/jpeg;base64,/9j/4A!!\">"));      // broken encoding
    assert(!cover("<img src=\"data:image/svg+xml;base64,PHN2Zz4=\">"));   // not a cover format
    // Bounded against hostile sizes only.
    assert(!cover(jpeg_page, 4));
    assert(cover(jpeg_page, 10));
}
