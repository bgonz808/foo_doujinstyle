#pragma once
// Attribution step 1: Job Object totals for the out-of-process worker (only this plugin's
// process tree), summarized for the foobar2000 console. The Windows query lives at the job
// release sites; this header is the portable, tested formatting.
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

namespace doujin::job_accounting {

struct Counters {
    std::uint64_t user_100ns = 0, kernel_100ns = 0;  // JOBOBJECT_BASIC_ACCOUNTING_INFORMATION
    std::uint64_t page_faults = 0, processes = 0;
    std::uint64_t peak_process_bytes = 0;            // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    std::uint64_t read_bytes = 0, read_ops = 0, write_bytes = 0, write_ops = 0;  // IO_COUNTERS
};

inline std::string summary(std::string_view role, const Counters& c) {
    const auto seconds = [](std::uint64_t ticks) {
        char text[32];
        std::snprintf(text, sizeof text, "%llu.%03llu", static_cast<unsigned long long>(ticks / 10'000'000),
                      static_cast<unsigned long long>(ticks / 10'000 % 1000));
        return std::string(text);
    };
    const auto mib = [](std::uint64_t bytes) {
        char text[32];
        std::snprintf(text, sizeof text, "%.1f", static_cast<double>(bytes) / (1024.0 * 1024.0));
        return std::string(text);
    };
    return "DoujinStyle: worker resources (" + std::string(role) + ") | CPU " + seconds(c.user_100ns) +
           " s user + " + seconds(c.kernel_100ns) + " s kernel | peak memory " + mib(c.peak_process_bytes) +
           " MiB | " + std::to_string(c.page_faults) + " page faults | read " + mib(c.read_bytes) + " MiB in " +
           std::to_string(c.read_ops) + " ops | wrote " + mib(c.write_bytes) + " MiB in " +
           std::to_string(c.write_ops) + " ops | " + std::to_string(c.processes) +
           (c.processes == 1 ? " process" : " processes");
}

}  // namespace doujin::job_accounting
