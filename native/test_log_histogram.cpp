// Axis labels for the statistics chart (owner request 2026-12-04): whole microseconds, milliseconds
// or seconds, in the unit a reader expects.
#include "log_histogram.hpp"
#include <cassert>

int main() {
    using namespace doujin::stats;
    assert(time_label(100) == "100 \xc2\xb5s" && time_label(500) == "500 \xc2\xb5s");
    assert(time_label(1'000) == "1 ms" && time_label(200'000) == "200 ms");
    assert(time_label(1'000'000) == "1 s" && time_label(2'000'000) == "2 s" && time_label(100'000'000) == "100 s");
}
