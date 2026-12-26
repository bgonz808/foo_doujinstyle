// The release page's embedded cover and the full cover's link.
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

    // The full cover's link; default_cover.png means no site cover.
    using doujin::page_cover::cover_link;
    using doujin::page_cover::no_cover;
    assert(cover_link(jpeg_page) == "covers/31077.jpg");
    assert(cover_link("<img src='./covers/31335.png'>") == "covers/31335.png");
    assert(cover_link("<img src=\"./covers/default_cover.png\">") == "covers/default_cover.png");
    assert(no_cover("<img src=\"./covers/default_cover.png\">"));
    assert(!no_cover(jpeg_page) && !no_cover("<html></html>"));
    assert(!cover_link("<a href=\"./covers/../index.php\">"));       // nothing outside covers/
    assert(!cover_link("<a href=\"https://elsewhere.test/covers/1.jpg\">"));  // the site's own only
    assert(!cover_link("<a href=\"./covers/1.php\">"));               // pictures only
    assert(!cover_link("<html>no link</html>"));
    // The layout of 2026 stamps the link with when the picture changed, and names it first in a style, escaped.
    const std::string stamped = R"x(<header class="album-hero" style="--cover:url(&quot;./covers/548.jpg?v=1623814685&quot;)">)x"
                                R"x(<a class="album-cover" href="./covers/548.jpg?v=1623814685"><img src="./covers/548.jpg?v=1623814685"></a>)x";
    using doujin::page_cover::stamped_cover_link;
    assert(cover_link(stamped) == "covers/548.jpg");                         // what is asked for
    assert(stamped_cover_link(stamped) == "covers/548.jpg?v=1623814685");    // what is kept
    assert(cover_link("\"./covers/548.jpg?v=1623814685\"") == "covers/548.jpg");  // a kept link reads back
    assert(stamped_cover_link(jpeg_page) == "covers/31077.jpg");             // no stamp: the plain link
    assert(!no_cover(stamped) && no_cover("<img src=\"./covers/default_cover.png?v=5\">"));
    // A stamp is digits; anything else after the name is not a cover's link.
    assert(!cover_link("<a href=\"./covers/1.jpg?v=abc\">") && !cover_link("<a href=\"./covers/1.jpg?x=1\">") &&
           !cover_link("<a href=\"./covers/1.jpg?v=\">") && !cover_link("<a href=\"./covers/1.php?v=1\">"));
}
