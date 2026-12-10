#include "etf/stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include <sys/resource.h>

#if defined(__APPLE__)
#include <mach/mach.h>
#elif defined(__linux__)
#include <fstream>
#endif

using namespace etf;
using Bytes = std::vector<std::uint8_t>;

namespace {

void put_u8(Bytes& out, std::uint8_t value) { out.push_back(value); }

void put_be16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void put_be32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
    out.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void put_be64(Bytes& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8)
        out.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
}

void put_string(Bytes& out, std::string_view value) {
    out.insert(out.end(), value.data(), value.data() + value.size());
}

void append_atom_utf8(Bytes& out, std::string_view name) {
    put_u8(out, TAG_ATOM_UTF8);
    put_be16(out, static_cast<std::uint16_t>(name.size()));
    put_string(out, name);
}

void append_small_integer(Bytes& out, std::uint8_t value) {
    put_u8(out, TAG_SMALL_INTEGER);
    put_u8(out, value);
}

void append_integer(Bytes& out, std::int32_t value) {
    put_u8(out, TAG_INTEGER);
    put_be32(out, static_cast<std::uint32_t>(value));
}

void append_float(Bytes& out, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    put_u8(out, TAG_NEW_FLOAT);
    put_be64(out, bits);
}

void append_binary(Bytes& out, const Bytes& value) {
    put_u8(out, TAG_BINARY);
    put_be32(out, static_cast<std::uint32_t>(value.size()));
    out.insert(out.end(), value.begin(), value.end());
}

void append_bit_binary(Bytes& out, const Bytes& value, std::uint8_t bits) {
    put_u8(out, TAG_BIT_BINARY);
    put_be32(out, static_cast<std::uint32_t>(value.size()));
    put_u8(out, bits);
    out.insert(out.end(), value.begin(), value.end());
}

void append_big(Bytes& out, const Bytes& digits) {
    put_u8(out, TAG_SMALL_BIG);
    put_u8(out, static_cast<std::uint8_t>(digits.size()));
    put_u8(out, 0);
    out.insert(out.end(), digits.begin(), digits.end());
}

Bytes build_document(std::uint32_t sequence, const Bytes& payload, const Bytes& digits) {
    Bytes doc;
    doc.reserve(1200);
    put_u8(doc, ETF_VERSION);
    put_u8(doc, TAG_MAP);
    put_be32(doc, 8);

    append_atom_utf8(doc, "seq");
    append_integer(doc, static_cast<std::int32_t>(sequence));

    append_atom_utf8(doc, "node");
    append_atom_utf8(doc, "rl-sampling-cluster-node-0");

    append_atom_utf8(doc, "score");
    append_float(doc, static_cast<double>(sequence) * 0.000001 + 0.25);

    append_atom_utf8(doc, "trailing_bits");
    append_bit_binary(doc, payload, static_cast<std::uint8_t>((sequence % 8U) + 1U));

    append_atom_utf8(doc, "payload");
    append_binary(doc, payload);

    append_atom_utf8(doc, "big_value");
    append_big(doc, digits);

    append_atom_utf8(doc, "tuple");
    put_u8(doc, TAG_SMALL_TUPLE);
    put_u8(doc, 3);
    append_small_integer(doc, static_cast<std::uint8_t>(sequence & 0xFFU));
    append_atom_utf8(doc, "nested-atom");
    append_binary(doc, Bytes{'x', 'y', 'z'});

    append_atom_utf8(doc, "irregular_list");
    put_u8(doc, TAG_LIST);
    put_be32(doc, 3);
    append_small_integer(doc, 1);
    append_small_integer(doc, 2);
    append_atom_utf8(doc, "element-atom");
    append_atom_utf8(doc, "nonempty-tail");

    return doc;
}

struct Stats {
    std::uint64_t events = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t atom_bytes = 0;
};

EventCallback make_stats_callback(Stats& stats) {
    return [&stats](const Event& event) {
        ++stats.events;
        if (event.kind == EventKind::BinaryData || event.kind == EventKind::BitBinaryData ||
            event.kind == EventKind::BigIntegerDigits) {
            stats.payload_bytes += event.data.size();
        }
        if (event.kind == EventKind::Atom) stats.atom_bytes += event.data.size();
    };
}

double elapsed_seconds(const std::chrono::steady_clock::time_point& start) {
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}

void print_report(std::uint64_t bytes, double seconds, const Stats& stats) {
    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
    const double decimal_mb = static_cast<double>(bytes) / 1'000'000.0;
    const double binary_mib = static_cast<double>(bytes) / (1024.0 * 1024.0);
    std::printf("bytes=%llu seconds=%.6f MB/s=%.2f MiB/s=%.2f events=%llu payload=%llu atom=%llu\n",
                static_cast<unsigned long long>(bytes), seconds, decimal_mb / seconds,
                binary_mib / seconds, static_cast<unsigned long long>(stats.events),
                static_cast<unsigned long long>(stats.payload_bytes),
                static_cast<unsigned long long>(stats.atom_bytes));
    std::printf("rusage_maxrss=%ld (macOS bytes; Linux KiB)\n", static_cast<long>(usage.ru_maxrss));
}

int run_memory_benchmark(std::uint64_t target_bytes, std::size_t chunk_kib) {
    Bytes payload(256);
    Bytes digits(32);
    std::mt19937 rng(0x51A7E202U);
    for (std::uint8_t& byte : payload) byte = static_cast<std::uint8_t>(rng() & 0xFFU);
    for (std::uint8_t& byte : digits) byte = static_cast<std::uint8_t>(rng() & 0xFFU);

    Stats stats;
    StreamParser parser(make_stats_callback(stats), Options{});
    Bytes chunk;
    chunk.reserve(chunk_kib * 1024U);
    std::uint64_t total = 0;
    std::uint32_t sequence = 0;
    const auto start = std::chrono::steady_clock::now();

    while (total < target_bytes) {
        Bytes document = build_document(++sequence, payload, digits);
        if (!chunk.empty() && chunk.size() + document.size() > chunk.capacity()) {
            FeedResult feed = parser.feed(std::span<const std::uint8_t>(chunk.data(), chunk.size()));
            total += chunk.size();
            if (!feed.ok) {
                std::cerr << "feed failed: " << error_code_name(parser.error().code) << ' '
                          << parser.error().offset << '\n';
                return 1;
            }
            chunk.clear();
        }
        chunk.insert(chunk.end(), document.begin(), document.end());
    }
    if (!chunk.empty()) {
        FeedResult feed = parser.feed(std::span<const std::uint8_t>(chunk.data(), chunk.size()));
        total += chunk.size();
        if (!feed.ok) {
            std::cerr << "final feed failed: " << error_code_name(parser.error().code) << ' '
                      << parser.error().offset << '\n';
            return 1;
        }
    }
    ParseResult result = parser.finish();
    const double seconds = elapsed_seconds(start);
    if (!result.ok) {
        std::cerr << "finish failed: " << error_code_name(result.error.code) << ' '
                  << result.error.offset << ' ' << result.error.message << '\n';
        return 1;
    }
    print_report(total, seconds, stats);
    return 0;
}

int generate_file(const std::string& path, std::uint64_t target_bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "cannot open " << path << '\n';
        return 1;
    }
    Bytes payload(256), digits(32);
    std::mt19937 rng(0x51A7E202U);
    for (std::uint8_t& byte : payload) byte = static_cast<std::uint8_t>(rng() & 0xFFU);
    for (std::uint8_t& byte : digits) byte = static_cast<std::uint8_t>(rng() & 0xFFU);

    std::uint64_t written = 0;
    std::uint32_t sequence = 0;
    while (written < target_bytes) {
        Bytes document = build_document(++sequence, payload, digits);
        output.write(reinterpret_cast<const char*>(document.data()),
                     static_cast<std::streamsize>(document.size()));
        written += document.size();
    }
    output.close();
    std::printf("generated %llu bytes to %s\n", static_cast<unsigned long long>(written), path.c_str());
    return 0;
}

int parse_file(const std::string& path, std::size_t chunk_kib) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "cannot open " << path << '\n';
        return 1;
    }
    Stats stats;
    StreamParser parser(make_stats_callback(stats), Options{});
    std::vector<char> buffer(chunk_kib * 1024U);
    std::uint64_t total = 0;
    const auto start = std::chrono::steady_clock::now();

    while (input) {
        input.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input.gcount();
        if (count <= 0) break;
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(buffer.data());
        FeedResult feed = parser.feed(std::span<const std::uint8_t>(bytes, static_cast<std::size_t>(count)));
        total += static_cast<std::uint64_t>(count);
        if (!feed.ok) {
            std::cerr << "parse failed: " << error_code_name(parser.error().code) << " at "
                      << parser.error().offset << ' ' << parser.error().message << '\n';
            return 1;
        }
    }
    ParseResult result = parser.finish();
    const double seconds = elapsed_seconds(start);
    if (!result.ok) {
        std::cerr << "finish failed: " << error_code_name(result.error.code) << " at "
                  << result.error.offset << ' ' << result.error.message << '\n';
        return 1;
    }
    print_report(total, seconds, stats);
    return 0;
}

void usage() {
    std::cerr << "usage:\n"
              << "  etf_bench mem [size_mib] [chunk_kib]\n"
              << "  etf_bench generate <path> <size_mib>\n"
              << "  etf_bench parse <path> [chunk_kib]\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && std::strcmp(argv[1], "mem") == 0) {
        const std::uint64_t size_mib = argc >= 3 ? static_cast<std::uint64_t>(std::strtoull(argv[2], nullptr, 10))
                                                 : 512ULL;
        const std::size_t chunk_kib = argc >= 4 ? static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10))
                                                : 1024U;
        return run_memory_benchmark(size_mib * 1024ULL * 1024ULL, chunk_kib);
    }
    if (argc >= 4 && std::strcmp(argv[1], "generate") == 0) {
        const std::uint64_t size_mib = std::strtoull(argv[3], nullptr, 10);
        return generate_file(argv[2], size_mib * 1024ULL * 1024ULL);
    }
    if (argc >= 3 && std::strcmp(argv[1], "parse") == 0) {
        const std::size_t chunk_kib = argc >= 4 ? static_cast<std::size_t>(std::strtoull(argv[3], nullptr, 10))
                                                : 1024U;
        return parse_file(argv[2], chunk_kib);
    }
    usage();
    return 2;
}
