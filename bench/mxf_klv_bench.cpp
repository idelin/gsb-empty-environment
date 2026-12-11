#include "mxf_klv/mxf_klv.hpp"

#include <algorithm>
#include <chrono>
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <vector>

using namespace mxf_klv;

namespace {

std::size_t parse_size(const std::string& text) {
    std::size_t multiplier = 1;
    std::string number = text;
    if (!text.empty()) {
        const char suffix = static_cast<char>(
            std::tolower(static_cast<unsigned char>(text.back())));
        if (suffix == 'k' || suffix == 'm' || suffix == 'g') {
            number = text.substr(0, text.size() - 1);
            multiplier = suffix == 'k' ? 1024U
                         : suffix == 'm' ? 1024U * 1024U
                                         : 1024U * 1024U * 1024U;
        }
    }
    return static_cast<std::size_t>(std::stoull(number) * multiplier);
}

class HashListener : public EventListener {
public:
    std::uint64_t payload_bytes = 0;
    std::uint64_t chunks = 0;
    std::uint64_t hash = UINT64_C(1469598103934665603);

    void on_event(const Event& event) override {
        if (event.type == Event::Type::PayloadChunk ||
            event.type == Event::Type::LocalValueChunk) {
            payload_bytes += event.data.size();
            ++chunks;
            for (Byte value : event.data) {
                hash ^= static_cast<std::uint64_t>(value);
                hash *= UINT64_C(1099511628211);
            }
        }
    }
};

} // namespace

int main(int argc, char** argv) {
    std::size_t total_bytes = 512U * 1024U * 1024U;
    std::size_t feed_size = 1024U * 1024U;
    std::size_t block_size = 64U * 1024U;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--bytes" && i + 1 < argc) {
            total_bytes = parse_size(argv[++i]);
        } else if (argument == "--feed-size" && i + 1 < argc) {
            feed_size = parse_size(argv[++i]);
        } else if (argument == "--block-size" && i + 1 < argc) {
            block_size = parse_size(argv[++i]);
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "Usage: mxf_klv_bench [--bytes 512M] "
                         "[--feed-size 1M] [--block-size 64K]\n";
            return 0;
        }
    }

    if (total_bytes == 0 || feed_size == 0 || block_size == 0) {
        std::cerr << "all sizes must be non-zero\n";
        return 1;
    }

    HashListener listener;
    Config config;
    config.payload_block_size = block_size;
    Parser parser(listener, config);

    const Key essence_key = make_key({
        0x06, 0x0E, 0x2B, 0x34, 0x01, 0x02, 0x01, 0x01,
        0x0D, 0x01, 0x03, 0x01, 0x01, 0x00, 0x00, 0x00});

    std::vector<Byte> header =
        std::vector<Byte>(essence_key.begin(), essence_key.end());
    std::size_t length_count = 0;
    for (std::uint64_t value = total_bytes; value != 0; value >>= 8) {
        ++length_count;
    }
    header.push_back(static_cast<Byte>(0x80U | length_count));
    for (std::size_t i = length_count; i-- > 0;) {
        header.push_back(static_cast<Byte>(
            (total_bytes >> (8U * i)) & 0xFFU));
    }

    std::vector<Byte> pattern(feed_size);
    for (std::size_t i = 0; i < pattern.size(); ++i) {
        pattern[i] = static_cast<Byte>((i * 131U + 17U) & 0xFFU);
    }

    const auto started = std::chrono::steady_clock::now();
    parser.feed(std::span<const Byte>(header.data(), header.size()));

    std::size_t remaining = total_bytes;
    while (remaining != 0) {
        const std::size_t take = std::min(feed_size, remaining);
        parser.feed(std::span<const Byte>(pattern.data(), take));
        remaining -= take;
    }
    parser.finish();
    const auto finished = std::chrono::steady_clock::now();

    const double seconds =
        std::chrono::duration<double>(finished - started).count();
    const double decimal_mb_per_second =
        static_cast<double>(total_bytes) / (1'000'000.0 * seconds);
    const double mib_per_second =
        static_cast<double>(total_bytes) / (1024.0 * 1024.0 * seconds);

    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);

    std::cout << "bytes=" << total_bytes
              << " feed_size=" << feed_size
              << " block_size=" << block_size
              << " elapsed_s=" << seconds
              << " throughput_mb_s=" << decimal_mb_per_second
              << " throughput_mib_s=" << mib_per_second
              << " payload_bytes=" << listener.payload_bytes
              << " chunks=" << listener.chunks
              << " fnv1a64=" << listener.hash
              << " max_rss_bytes=" << usage.ru_maxrss << '\n';

    return listener.payload_bytes == total_bytes ? 0 : 1;
}
