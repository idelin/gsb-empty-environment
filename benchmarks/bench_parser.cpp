#include "mtfin/parser.hpp"

#include <algorithm>
#include <chrono>
#include <ctime>
#include <cstdint>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>
#include <string_view>

#if defined(__APPLE__) || defined(__unix__)
#include <sys/resource.h>
#endif

namespace {

class CountingHandler final : public mtfin::Handler {
public:
    void on_event(const mtfin::Event& event) override {
        ++events;
        if (event.kind == mtfin::EventKind::stream_end) {
            status = event.stream_status;
        }
    }

    std::uint64_t events = 0;
    mtfin::StreamStatus status = mtfin::StreamStatus::empty;
};

std::string make_chunk() {
    constexpr std::string_view message =
        "{1:F01BANKBEBBAXXX0000000000}\n"
        "{2:I103BANKDEFFXXXXN}\n"
        "{3:{108:MYREF}{121:BLOCK3}}\n"
        "{4:\n"
        ":20:REFERENCE\n"
        ":23B:CRED\n"
        ":32A:251231USD1000,00\n"
        ":16R:GENL\n"
        ":23G:NEWM\n"
        ":16R:SUBS\n"
        ":95P::SELL//US123456789\n"
        ":16S:SUBS\n"
        ":16S:GENL\n"
        ":70E:LINE ONE\n"
        "LINE TWO\n"
        "-}\n"
        "{5:{CHK:1234567890AB}}\n";

    std::string chunk;
    chunk.reserve((1U << 20U) + message.size());
    while (chunk.size() + message.size() <= (1U << 20U)) {
        chunk.append(message);
    }
    return chunk;
}

std::uint64_t peak_resident_bytes() {
#if defined(__APPLE__) || defined(__unix__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
        return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024U;
#endif
    }
#endif
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t total_bytes = 512ULL * 1024ULL * 1024ULL;
    if (argc > 1) {
        total_bytes = std::strtoull(argv[1], nullptr, 10) * 1024ULL * 1024ULL;
    }

    const std::string chunk = make_chunk();
    total_bytes = (total_bytes / chunk.size()) * chunk.size();
    if (total_bytes == 0) {
        total_bytes = chunk.size();
    }
    CountingHandler handler;
    mtfin::Parser parser(handler);

    const auto start = std::chrono::steady_clock::now();
    const std::clock_t cpu_start = std::clock();
    std::uint64_t sent = 0;
    while (sent < total_bytes) {
        const std::size_t remaining =
            static_cast<std::size_t>(total_bytes - sent);
        const std::size_t count = std::min(chunk.size(), remaining);
        parser.feed(std::string_view(chunk.data(), count));
        sent += count;
    }
    parser.finish();
    const auto end = std::chrono::steady_clock::now();
    const std::clock_t cpu_end = std::clock();

    const double seconds =
        std::chrono::duration<double>(end - start).count();
    const double mib = static_cast<double>(total_bytes) / (1024.0 * 1024.0);
    const double mb = static_cast<double>(total_bytes) / 1'000'000.0;
    const double cpu_seconds =
        static_cast<double>(cpu_end - cpu_start) / CLOCKS_PER_SEC;

    std::cout << std::fixed << std::setprecision(3)
              << "bytes=" << total_bytes << " events=" << handler.events
              << " status=" << mtfin::to_string(handler.status) << '\n'
              << "seconds=" << seconds << " MiB/s=" << mib / seconds
              << " MB/s=" << mb / seconds
              << " cpu_seconds=" << cpu_seconds
              << " cpu_MB/s=" << mb / cpu_seconds
              << " peak_rss=" << peak_resident_bytes() << '\n';
    return handler.status == mtfin::StreamStatus::complete ? 0 : 2;
}
