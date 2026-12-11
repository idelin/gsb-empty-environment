#include <nitf/decoder.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(__unix__) || defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

using Byte = std::byte;

void append_ascii(std::vector<Byte>& output, std::size_t width, std::string_view value) {
    if (value.size() > width) {
        throw std::invalid_argument("benchmark fixed field too long");
    }
    output.insert(output.end(), reinterpret_cast<const Byte*>(value.data()),
                   reinterpret_cast<const Byte*>(value.data()) + value.size());
    output.insert(output.end(), width - value.size(), Byte{' '});
}

void append_decimal(std::vector<Byte>& output, std::size_t width, std::uint64_t value) {
    const std::string text = std::to_string(value);
    if (text.size() > width) {
        throw std::invalid_argument("benchmark decimal field too wide");
    }
    output.insert(output.end(), width - text.size(), Byte{'0'});
    output.insert(output.end(), reinterpret_cast<const Byte*>(text.data()),
                   reinterpret_cast<const Byte*>(text.data()) + text.size());
}

void patch_decimal(std::vector<Byte>& output, std::size_t offset, std::size_t width,
                  std::uint64_t value) {
    const std::string text = std::to_string(value);
    for (std::size_t i = 0; i < width - text.size(); ++i) {
        output[offset + i] = Byte{'0'};
    }
    std::memcpy(output.data() + offset + width - text.size(), text.data(), text.size());
}

std::vector<Byte> build_benchmark_header(std::uint64_t image_data_length,
                                         std::size_t chunk_block_size) {
    std::vector<Byte> subheader;
    append_ascii(subheader, 2, "IM");
    append_ascii(subheader, 10, "BENCHIMG01");
    subheader.insert(subheader.end(), 52, Byte{' '});

    std::vector<Byte> header;
    append_ascii(header, 4, "NITF");
    append_ascii(header, 5, "02.10");
    append_decimal(header, 2, 6);
    append_ascii(header, 4, "BF01");
    append_ascii(header, 10, "BENCHSTA01");
    append_ascii(header, 14, "20261212000000");
    append_ascii(header, 80, "NITF STREAM THROUGHPUT BENCHMARK");

    const auto security = [&](std::size_t width, std::string_view value) {
        append_ascii(header, width, value);
    };
    security(1, "U");
    security(2, "US");
    security(11, "");
    security(2, "");
    security(20, "");
    security(2, "");
    security(8, "");
    security(4, "");
    security(1, "");
    security(8, "");
    security(43, "");
    security(1, "");
    security(26, "");
    security(1, "");
    security(20, "");
    security(1, "");
    security(8, "");
    security(15, "");

    append_decimal(header, 5, 0);
    append_decimal(header, 5, 0);
    append_ascii(header, 1, "0");
    header.insert(header.end(), {Byte{0}, Byte{0}, Byte{0}});
    append_ascii(header, 24, "BENCH ORGANIZATION");
    append_ascii(header, 18, "555-0100");

    if (header.size() != 349U) {
        throw std::runtime_error("benchmark prefix offset changed");
    }
    append_decimal(header, 12, 0); // FL patch.
    append_decimal(header, 6, 0);  // HL patch.

    append_decimal(header, 3, 1); // NUMI.
    append_decimal(header, 6, subheader.size());
    append_decimal(header, 10, image_data_length);

    append_decimal(header, 3, 0); // NUMS.
    append_decimal(header, 3, 0); // NUMX.
    append_decimal(header, 3, 0); // NUMT.
    append_decimal(header, 3, 0); // NUMDES.
    append_decimal(header, 3, 0); // NUMRES.

    append_decimal(header, 5, 0); // UDHDL empty.
    append_decimal(header, 5, 0); // XHDL empty.

    const std::uint64_t header_length = header.size();
    const std::uint64_t file_length =
        header_length + static_cast<std::uint64_t>(subheader.size()) + image_data_length;
    patch_decimal(header, 349, 12, file_length);
    patch_decimal(header, 361, 6, header_length);

    (void)chunk_block_size;
    return header;
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t data_bytes = 1ULL << 30;
    std::size_t feed_chunk = 1U << 20;
    std::size_t data_block = 64U * 1024U;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--bytes" && i + 1 < argc) {
            data_bytes = std::stoull(argv[++i]);
        } else if (argument == "--chunk-size" && i + 1 < argc) {
            feed_chunk = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "--block-size" && i + 1 < argc) {
            data_block = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: nitf_bench [--bytes N] [--chunk-size N] [--block-size N]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << '\n';
            return 2;
        }
    }

    if (feed_chunk == 0) {
        feed_chunk = 1;
    }

    const std::vector<Byte> header = build_benchmark_header(data_bytes, data_block);
    std::vector<Byte> subheader;
    append_ascii(subheader, 2, "IM");
    append_ascii(subheader, 10, "BENCHIMG01");
    subheader.insert(subheader.end(), 52, Byte{' '});
    const std::vector<Byte> pattern_chunk(feed_chunk, Byte{0x5A});

    nitf::Options options;
    options.data_block_size = data_block;

    std::uint64_t observed_data_bytes = 0;
    std::uint64_t data_events = 0;
    std::uint64_t all_events = 0;
    std::uint64_t payload_checksum = 0;
    nitf::Decoder decoder(
        [&](const nitf::Event& event) {
            ++all_events;
            if (event.kind == nitf::EventKind::Data) {
                observed_data_bytes += event.data.bytes.size();
                ++data_events;
                for (const Byte value : event.data.bytes) {
                    payload_checksum += static_cast<std::uint64_t>(
                        static_cast<unsigned char>(value));
                }
            }
        },
        options);

    const auto start = std::chrono::steady_clock::now();
    decoder.feed(std::span<const Byte>(header.data(), header.size()));
    decoder.feed(std::span<const Byte>(subheader.data(), subheader.size()));

    std::uint64_t remaining = data_bytes;
    while (remaining > 0) {
        const std::size_t length =
            static_cast<std::size_t>(std::min<std::uint64_t>(feed_chunk, remaining));
        decoder.feed(std::span<const Byte>(pattern_chunk.data(), length));
        remaining -= length;
    }
    const nitf::DecodeStats stats = decoder.finish();
    const auto stop = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(stop - start).count();

    const std::uint64_t total_stream_bytes =
        header.size() + subheader.size() + data_bytes;
    const double total_mib = static_cast<double>(total_stream_bytes) / (1024.0 * 1024.0);
    const double data_mib = static_cast<double>(data_bytes) / (1024.0 * 1024.0);
    double max_rss_mib = 0.0;
#if defined(__unix__) || defined(__APPLE__)
    struct rusage resource_usage{};
    if (getrusage(RUSAGE_SELF, &resource_usage) == 0) {
#if defined(__APPLE__)
        max_rss_mib = static_cast<double>(resource_usage.ru_maxrss) / (1024.0 * 1024.0);
#else
        max_rss_mib = static_cast<double>(resource_usage.ru_maxrss) / 1024.0;
#endif
    }
#endif

    std::cout << "outcome=" << nitf::to_string(stats.outcome)
              << " total_bytes=" << total_stream_bytes
              << " data_bytes=" << data_bytes
              << " elapsed_s=" << seconds
              << " total_MiB_s=" << total_mib / seconds
              << " data_MiB_s=" << data_mib / seconds
              << " data_events=" << data_events
              << " events=" << all_events
              << " observed_data_bytes=" << observed_data_bytes
              << " checksum=" << payload_checksum
              << " max_rss_MiB=" << max_rss_mib
              << " errors=" << stats.error_count << '\n';

    const std::uint64_t expected_checksum = data_bytes * 0x5AU;
    if (stats.outcome != nitf::FinishOutcome::Complete ||
        observed_data_bytes != data_bytes || payload_checksum != expected_checksum ||
        stats.error_count != 0) {
        std::cerr << "benchmark validation failed\n";
        return 1;
    }
    return 0;
}
