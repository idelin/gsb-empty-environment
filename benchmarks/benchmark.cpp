#include "matstream/matstream.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

bool g_big_endian = false;

void put_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    if (g_big_endian) {
        out.push_back(static_cast<std::uint8_t>(value >> 8));
        out.push_back(static_cast<std::uint8_t>(value));
    } else {
        out.push_back(static_cast<std::uint8_t>(value));
        out.push_back(static_cast<std::uint8_t>(value >> 8));
    }
}

void put_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    if (g_big_endian) {
        for (int i = 3; i >= 0; --i) {
            out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    } else {
        for (int i = 0; i < 4; ++i) {
            out.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }
    }
}

std::uint64_t resident_peak() {
#if defined(__APPLE__)
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::uint64_t>(usage.ru_maxrss);
    }
#else
    rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024u;
    }
#endif
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t megabytes = 256;
    g_big_endian = argc > 2 && std::strcmp(argv[2], "big") == 0;
    if (argc > 1) {
        megabytes = std::strtoull(argv[1], nullptr, 10);
    }
    if (megabytes == 0) {
        megabytes = 1;
    }

    const std::uint64_t data_bytes = megabytes * 1024u * 1024u;
    const std::uint64_t element_count = data_bytes / 8u;
    if (data_bytes > 0xffffffffu) {
        std::fprintf(stderr, "This benchmark uses one <4GiB miMATRIX element.\n");
        return 2;
    }

    std::vector<std::uint8_t> prefix(128, 0);
    prefix[0] = 'B';
    prefix[1] = 'E';
    prefix[2] = 'N';
    prefix[3] = 'C';
    prefix[124] = g_big_endian ? 1 : 0;
    prefix[125] = g_big_endian ? 0 : 1;
    prefix[126] = g_big_endian ? 'M' : 'I';
    prefix[127] = g_big_endian ? 'I' : 'M';

    // matrix payload: flags(16) + dims(16) + name(8) + data tag(8) + data
    const std::uint64_t payload_size = 16u + 16u + 8u + 8u + data_bytes;
    put_u32(prefix, static_cast<std::uint32_t>(matstream::ElementType::matrix));
    put_u32(prefix, static_cast<std::uint32_t>(payload_size));

    put_u32(prefix, static_cast<std::uint32_t>(matstream::ElementType::uint32));
    put_u32(prefix, 8);
    put_u32(prefix, static_cast<std::uint32_t>(matstream::MatrixClass::double_));
    put_u32(prefix, 0);

    put_u32(prefix, static_cast<std::uint32_t>(matstream::ElementType::int32));
    put_u32(prefix, 8);
    put_u32(prefix, static_cast<std::uint32_t>(element_count));
    put_u32(prefix, 1);

    put_u16(prefix, static_cast<std::uint16_t>(matstream::ElementType::int8));
    put_u16(prefix, 2);
    prefix.push_back('x');
    prefix.push_back(0);
    prefix.push_back(0);
    prefix.push_back(0);

    put_u32(prefix, static_cast<std::uint32_t>(matstream::ElementType::double_));
    put_u32(prefix, static_cast<std::uint32_t>(data_bytes));

    std::vector<std::uint8_t> chunk(1024u * 1024u, 0);
    double value = 1.25;
    for (std::size_t offset = 0; offset + 8 <= chunk.size(); offset += 8) {
        if (g_big_endian) {
            std::uint64_t bits = 0;
            std::memcpy(&bits, &value, 8);
            for (int i = 0; i < 8; ++i) {
                chunk[offset + static_cast<std::size_t>(i)] =
                    static_cast<std::uint8_t>(bits >> (8 * (7 - i)));
            }
        } else {
            std::memcpy(chunk.data() + offset, &value, 8);
        }
    }

    std::uint64_t numeric_bytes = 0;
    std::uint64_t events = 0;
    matstream::StreamParser parser(
        [&](const matstream::Event& event) {
            ++events;
            if (event.kind == matstream::EventKind::numeric_chunk) {
                numeric_bytes +=
                    std::get<matstream::NumericChunkEvent>(event.data)
                        .source_bytes;
            }
            return true;
        },
        matstream::ParserConfig{});

    const auto start = std::chrono::steady_clock::now();
    if (!parser.feed(prefix.data(), prefix.size())) {
        std::fprintf(stderr, "prefix parse failed\n");
        return 1;
    }
    std::uint64_t remaining = data_bytes;
    while (remaining > 0) {
        const std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(remaining, chunk.size()));
        if (!parser.feed(chunk.data(), take)) {
            std::fprintf(stderr, "data parse failed\n");
            return 1;
        }
        remaining -= take;
    }
    const bool finished = parser.finish();
    const auto end = std::chrono::steady_clock::now();
    if (!finished) {
        std::fprintf(stderr, "finish failed\n");
        return 1;
    }

    const double seconds =
        std::chrono::duration<double>(end - start).count();
    const double mbps =
        static_cast<double>(data_bytes) / (1024.0 * 1024.0) / seconds;
    std::printf("endian=%s bytes=%llu numeric_bytes=%llu events=%llu seconds=%.6f "
                "throughput=%.1f MiB/s peak_rss=%llu bytes\n",
                g_big_endian ? "big" : "little",
                static_cast<unsigned long long>(data_bytes),
                static_cast<unsigned long long>(numeric_bytes),
                static_cast<unsigned long long>(events), seconds, mbps,
                static_cast<unsigned long long>(resident_peak()));
    return numeric_bytes == data_bytes ? 0 : 1;
}
