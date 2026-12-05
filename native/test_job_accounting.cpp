// Attribution step 1: the worker job's own resource totals (CPU, memory, faults, I/O), read
// before the job is released, summarized in one console line per worker session.
#include "job_accounting.hpp"
#include <cassert>
#include <string>

int main() {
    using doujin::job_accounting::Counters;
    using doujin::job_accounting::summary;
    Counters c;
    c.user_100ns = 12'340'000;      // 1.234 s
    c.kernel_100ns = 2'100'000;     // 0.210 s
    c.page_faults = 1234;
    c.processes = 1;
    c.peak_process_bytes = 44'040'192;  // 42.0 MiB
    c.read_bytes = 3'355'443;           // 3.2 MiB
    c.read_ops = 12;
    c.write_bytes = 524'288;            // 0.5 MiB
    c.write_ops = 4;
    assert(summary("search", c) ==
           "DoujinStyle: worker resources (search) | CPU 1.234 s user + 0.210 s kernel | peak memory 42.0 MiB"
           " | 1234 page faults | read 3.2 MiB in 12 ops | wrote 0.5 MiB in 4 ops | 1 process");
    Counters idle;
    idle.processes = 2;
    assert(summary("charts", idle) ==
           "DoujinStyle: worker resources (charts) | CPU 0.000 s user + 0.000 s kernel | peak memory 0.0 MiB"
           " | 0 page faults | read 0.0 MiB in 0 ops | wrote 0.0 MiB in 0 ops | 2 processes");
}
