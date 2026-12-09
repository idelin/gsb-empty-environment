#include "stdf4/stdf4.hpp"
#include "stdf4/fast.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

using namespace stdf4;

namespace {

class BenchWriter {
public:
    void u8(std::uint8_t value) { data_.push_back(value); }

    void u16(std::uint16_t value) {
        data_.push_back(static_cast<std::uint8_t>(value & 0xFF));
        data_.push_back(static_cast<std::uint8_t>(value >> 8));
    }

    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            data_.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
    }

    void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }

    void f32(float value) {
        std::uint32_t bits;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }

    void c_n(const char* value) {
        const std::size_t length = std::strlen(value);
        u8(static_cast<std::uint8_t>(length));
        data_.insert(data_.end(), value, value + length);
    }

    const std::vector<std::uint8_t>& data() const noexcept { return data_; }

private:
    std::vector<std::uint8_t> data_;
};

void append_record(std::vector<std::uint8_t>& output, std::uint8_t type,
                   std::uint8_t subtype, const std::vector<std::uint8_t>& body) {
    BenchWriter header;
    header.u16(static_cast<std::uint16_t>(body.size()));
    header.u8(type);
    header.u8(subtype);
    output.insert(output.end(), header.data().begin(), header.data().end());
    output.insert(output.end(), body.begin(), body.end());
}

void write_ptr(BenchWriter& writer, std::uint8_t head, std::uint8_t site,
               std::uint32_t test_number, float result) {
    writer.u8(head);
    writer.u8(site);
    writer.u32(test_number);
    writer.u8(0);
    writer.u8(0);
    writer.f32(result);
    writer.c_n("BENCH-VOLTAGE");
    writer.c_n("");
    writer.u8(0);
    writer.u8(0);
    writer.u8(static_cast<std::uint8_t>(-2));
    writer.u8(static_cast<std::uint8_t>(-2));
    writer.f32(1.0f);
    writer.f32(3.0f);
    writer.c_n("V");
    writer.c_n("%.4f");
    writer.c_n("");
    writer.c_n("");
    writer.f32(0.9f);
    writer.f32(3.1f);
}

std::vector<std::uint8_t> build_mixed_block(std::size_t target_size) {
    std::vector<std::uint8_t> block;
    block.reserve(target_size + 8192);
    std::uint32_t sequence = 0;
    while (block.size() < target_size) {
        {
            BenchWriter far;
            far.u8(2);
            far.u8(4);
            append_record(block, 0, 10, far.data());
        }

        for (std::uint8_t site = 0; site < 8; ++site) {
            {
                BenchWriter pir;
                pir.u8(1);
                pir.u8(site);
                append_record(block, 5, 10, pir.data());
            }
            {
                BenchWriter ptr;
                write_ptr(ptr, 1, site, 100000u + sequence++, 1.25f + site * 0.01f);
                append_record(block, 15, 10, ptr.data());
            }
            {
                BenchWriter prr;
                prr.u8(1);
                prr.u8(site);
                prr.u8(site == 7 ? 0x08 : 0x00);
                prr.u16(1);
                prr.u16(site == 7 ? 2 : 1);
                prr.u16(site == 7 ? 2 : 1);
                prr.i16(static_cast<std::int16_t>(site * 3));
                prr.i16(-static_cast<std::int16_t>(site * 2));
                prr.u32(sequence);
                prr.c_n(("DIE-" + std::to_string(sequence)).c_str());
                prr.c_n("");
                prr.u8(0);
                append_record(block, 5, 20, prr.data());
            }
        }

        {
            BenchWriter mpr;
            mpr.u32(300000u + sequence++);
            mpr.u8(1);
            mpr.u8(0);
            mpr.u8(0);
            mpr.u8(0);
            mpr.u16(8);
            mpr.u16(4);
            mpr.u8(0x21);
            mpr.u8(0xF3);
            mpr.u8(0x45);
            mpr.u8(0x00);
            mpr.f32(1.0f);
            mpr.f32(2.0f);
            mpr.f32(3.0f);
            mpr.f32(4.0f);
            mpr.c_n("MPR");
            mpr.c_n("");
            mpr.u8(0);
            mpr.u8(0);
            mpr.u8(-1);
            mpr.u8(-1);
            mpr.f32(0.0f);
            mpr.f32(10.0f);
            mpr.f32(1.0f);
            mpr.f32(2.0f);
            mpr.u8(0);
            mpr.c_n("mA");
            mpr.c_n("%.2f");
            mpr.c_n("");
            mpr.c_n("");
            mpr.f32(0.0f);
            mpr.f32(10.0f);
            append_record(block, 15, 15, mpr.data());
        }

        {
            BenchWriter gdr;
            gdr.u16(6);
            gdr.u8(1); gdr.u8(42);
            gdr.u8(2); gdr.u16(0x1234);
            gdr.u8(7); gdr.f32(2.5f);
            gdr.u8(10); gdr.c_n("GDR-BENCH");
            gdr.u8(12); gdr.u16(12); gdr.u8(0xFF); gdr.u8(0x0F);
            gdr.u8(13); gdr.u8(0x0C);
            append_record(block, 50, 10, gdr.data());
        }
    }
    return block;
}

std::vector<std::uint8_t> build_tiny_block(std::size_t target_size) {
    std::vector<std::uint8_t> block;
    block.reserve(target_size + 1024);
    while (block.size() < target_size) {
        BenchWriter far;
        far.u8(2);
        far.u8(4);
        append_record(block, 0, 10, far.data());
        for (int i = 0; i < 1024; ++i) {
            BenchWriter pir;
            pir.u8(static_cast<std::uint8_t>(1 + (i & 3)));
            pir.u8(static_cast<std::uint8_t>(i & 7));
            append_record(block, 5, 10, pir.data());
        }
    }
    return block;
}

struct CountingListener : fast::Handler {
    std::uint64_t records = 0;
    std::uint64_t fields = 0;
    bool count_fields = true;

    void on_field(const fast::FieldView&) override {
        if (count_fields) ++fields;
    }
    void on_record(const fast::RecordView&) override { ++records; }
};

std::uint64_t parse_number(const char* text, std::uint64_t fallback) {
    if (text == nullptr) return fallback;
    return static_cast<std::uint64_t>(std::strtoull(text, nullptr, 10));
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t target_bytes = 256ULL << 20;
    std::size_t chunk_size = 64u << 10;
    double minimum_mbps = 0.0;
    double max_rss_limit_mib = 0.0;
    bool emit_fields = true;
    std::string pattern = "mixed";

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--bytes" && i + 1 < argc) {
            target_bytes = parse_number(argv[++i], target_bytes);
        } else if (argument == "--chunk" && i + 1 < argc) {
            chunk_size = static_cast<std::size_t>(parse_number(argv[++i], chunk_size));
        } else if (argument == "--min-mbps" && i + 1 < argc) {
            minimum_mbps = std::strtod(argv[++i], nullptr);
        } else if (argument == "--max-rss-mib" && i + 1 < argc) {
            max_rss_limit_mib = std::strtod(argv[++i], nullptr);
        } else if (argument == "--events" && i + 1 < argc) {
            emit_fields = parse_number(argv[++i], emit_fields ? 1 : 0) != 0;
        } else if (argument == "--pattern" && i + 1 < argc) {
            pattern = argv[++i];
        } else if (argument == "--help") {
            std::printf("usage: stdf4_bench [--bytes N] [--chunk N] [--events 0|1] "
                        "[--pattern mixed|tiny] [--min-mbps MB/s] [--max-rss-mib MiB]\n");
            return 0;
        }
    }

    const std::size_t block_target = 1u << 20;
    std::vector<std::uint8_t> block = pattern == "tiny"
                                          ? build_tiny_block(block_target)
                                          : build_mixed_block(block_target);

    CountingListener listener;
    Options options;
    options.emit_field_events = emit_fields;
    listener.count_fields = emit_fields;
    fast::Parser parser(listener, options);

    const auto start = std::chrono::steady_clock::now();
    std::uint64_t processed = 0;
    while (processed < target_bytes) {
        for (std::size_t offset = 0; offset < block.size(); offset += chunk_size) {
            const std::size_t count = std::min(chunk_size, block.size() - offset);
            if (parser.feed(block.data() + offset, count) != FeedStatus::Ok) {
                const ParseError& error = parser.error();
                std::fprintf(stderr, "benchmark parse failed: %s @ %llu: %s\n",
                             error.category.c_str(),
                             static_cast<unsigned long long>(error.offset),
                             error.message.c_str());
                return 2;
            }
        }
        processed += block.size();
    }
    if (parser.finish() != FeedStatus::Ok) {
        std::fprintf(stderr, "benchmark finish failed: %s\n",
                     parser.error().category.c_str());
        return 2;
    }
    const auto finish = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration_cast<std::chrono::duration<double>>(finish - start).count();
    const double mib = static_cast<double>(processed) / (1024.0 * 1024.0);
    const double mib_per_second = mib / seconds;
    const double mb_per_second = static_cast<double>(processed) / (1000.0 * 1000.0) / seconds;

    double max_rss_mib = 0.0;
#if defined(__APPLE__)
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        max_rss_mib = static_cast<double>(usage.ru_maxrss) / (1024.0 * 1024.0);
    }
#elif defined(__linux__)
    struct rusage usage{};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        max_rss_mib = static_cast<double>(usage.ru_maxrss) / 1024.0;
    }
#endif

    std::printf("pattern=%s events=%s bytes=%llu chunk=%zu records=%llu fields=%llu "
                "seconds=%.4f throughput=%.2f MiB/s (%.2f MB/s) max_rss=%.2f MiB\n",
                pattern.c_str(), emit_fields ? "on" : "off",
                static_cast<unsigned long long>(processed), chunk_size,
                static_cast<unsigned long long>(listener.records),
                static_cast<unsigned long long>(listener.fields), seconds,
                mib_per_second, mb_per_second, max_rss_mib);

    if (minimum_mbps > 0.0 && mb_per_second < minimum_mbps) {
        std::fprintf(stderr, "throughput %.2f MB/s below required %.2f MB/s\n",
                     mb_per_second, minimum_mbps);
        return 1;
    }
    if (max_rss_limit_mib > 0.0 && max_rss_mib > max_rss_limit_mib) {
        std::fprintf(stderr, "max RSS %.2f MiB exceeds budget %.2f MiB\n",
                     max_rss_mib, max_rss_limit_mib);
        return 1;
    }
    return 0;
}
