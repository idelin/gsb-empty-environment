#include "bufr_stream/bufr.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <sys/resource.h>
#include <vector>

namespace {

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void append_u24(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>((value >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(value & 0xFF));
}

std::uint16_t wire_code(std::uint32_t code) {
    const std::uint32_t f = code / 100000U;
    const std::uint32_t x = (code / 1000U) % 100U;
    const std::uint32_t y = code % 1000U;
    return static_cast<std::uint16_t>((f << 14) | (x << 8) | y);
}

class BitWriter {
public:
    void write(std::uint64_t value, unsigned bits) {
        for (int bit = static_cast<int>(bits) - 1; bit >= 0; --bit) {
            const std::size_t byte = count_ / 8;
            const unsigned shift = static_cast<unsigned>(7 - count_ % 8);
            if (byte >= bytes_.size()) bytes_.push_back(0);
            if ((value >> bit) & 1ULL) bytes_[byte] |= static_cast<std::uint8_t>(1U << shift);
            ++count_;
        }
    }

    std::vector<std::uint8_t> finish() {
        while (count_ % 8) write(0, 1);
        return bytes_;
    }

private:
    std::vector<std::uint8_t> bytes_;
    std::size_t count_ = 0;
};

std::vector<std::uint8_t> build_bench_message(
    std::uint16_t subsets, bool compressed, const std::vector<unsigned>& widths) {
    std::vector<std::uint32_t> descriptors;
    for (std::uint32_t index = 1; index <= 8; ++index) {
        const std::uint32_t code = 63000U + index;
        descriptors.push_back(code);
    }

    BitWriter bits;
    if (!compressed) {
        for (std::uint32_t subset = 0; subset < subsets; ++subset) {
            for (std::uint32_t field = 0; field < 8; ++field) {
                const unsigned width = widths[field];
                const std::uint64_t mask = width == 64 ? ~0ULL : ((1ULL << width) - 1);
                const std::uint64_t value =
                    (static_cast<std::uint64_t>(subset) * 131ULL + field * 17ULL + 1ULL) & mask;
                bits.write(value, width);
            }
        }
    } else {
        for (std::uint32_t field = 0; field < 8; ++field) {
            bits.write(1000000ULL + field, 64);
            bits.write(8, 6);
            for (std::uint32_t subset = 0; subset < subsets; ++subset) {
                bits.write(subset + field, 8);
            }
        }
    }
    const std::vector<std::uint8_t> data = bits.finish();

    std::vector<std::uint8_t> section1;
    append_u24(section1, 22);
    section1.push_back(0);
    append_u16(section1, 38);
    append_u16(section1, 0);
    for (int i = 0; i < 7; ++i) section1.push_back(0);
    append_u16(section1, 2026);
    section1.push_back(12);
    section1.push_back(12);
    section1.push_back(0);
    section1.push_back(0);
    section1.push_back(0);

    std::vector<std::uint8_t> section3;
    append_u24(section3, 7U + descriptors.size() * 2U);
    section3.push_back(0);
    append_u16(section3, subsets);
    section3.push_back(compressed ? 0xC0U : 0x80U);
    for (std::uint32_t code : descriptors) append_u16(section3, wire_code(code));

    std::vector<std::uint8_t> section4;
    append_u24(section4, 4U + data.size());
    section4.push_back(0);
    section4.insert(section4.end(), data.begin(), data.end());

    std::vector<std::uint8_t> message;
    message.insert(message.end(), {'B', 'U', 'F', 'R'});
    const std::uint32_t total = static_cast<std::uint32_t>(
        8U + section1.size() + section3.size() + section4.size() + 4U);
    append_u24(message, total);
    message.push_back(4);
    message.insert(message.end(), section1.begin(), section1.end());
    message.insert(message.end(), section3.begin(), section3.end());
    message.insert(message.end(), section4.begin(), section4.end());
    message.insert(message.end(), {'7', '7', '7', '7'});
    return message;
}

class CountingSink final : public bufr::EventSink {
public:
    void message_end(const bufr::MessageInfo&) override { ++messages; }
    void field(const bufr::Field&) override { ++fields; }
    void error(const bufr::DecodeError& error, std::uint64_t) override {
        ++errors;
        last_error = error.message;
    }

    std::uint64_t messages = 0;
    std::uint64_t fields = 0;
    std::uint64_t errors = 0;
    std::string last_error;
};

std::uint64_t peak_rss_bytes() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    return static_cast<std::uint64_t>(usage.ru_maxrss);
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) * 1024ULL;
#endif
}

} // namespace

int main(int argc, char** argv) {
    std::uint64_t target_bytes = 256ULL * 1024ULL * 1024ULL;
    std::size_t chunk_size = 64U * 1024U;
    bool compressed = false;
    std::uint16_t subsets = 64;
    std::vector<unsigned> widths(8, 64U);

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--bytes" && i + 1 < argc)
            target_bytes = std::strtoull(argv[++i], nullptr, 10);
        else if (argument == "--chunk" && i + 1 < argc)
            chunk_size = static_cast<std::size_t>(std::strtoull(argv[++i], nullptr, 10));
        else if (argument == "--compressed")
            compressed = true;
        else if (argument == "--realistic")
            widths = {7U, 10U, 12U, 15U, 16U, 24U, 32U, 9U};
        else if (argument == "--subsets" && i + 1 < argc)
            subsets = static_cast<std::uint16_t>(std::atoi(argv[++i]));
        else if (argument == "--help") {
            std::cout << "usage: bufr_bench [--bytes N] [--chunk N] [--subsets N] [--compressed]\n";
            return 0;
        }
    }

    bufr::TableRegistry registry;
    const std::vector<std::uint8_t> message =
        build_bench_message(subsets, compressed, widths);
    for (std::uint32_t index = 1; index <= 8; ++index) {
        registry.add_table_b(
            {63000U + index, "wide", "Numeric", 0, 0, widths[index - 1]});
    }

    const std::uint64_t repeats = std::max<std::uint64_t>(1, target_bytes / message.size());
    const std::uint64_t total_bytes = repeats * message.size();
    std::vector<std::uint8_t> chunk(chunk_size);
    CountingSink sink;
    bufr::StreamDecoder decoder(registry, sink);

    const auto wall_start = std::chrono::steady_clock::now();
    double decode_seconds = 0.0;
    std::uint64_t sent = 0;
    std::size_t message_offset = 0;
    while (sent < total_bytes) {
        const std::size_t size = static_cast<std::size_t>(
            std::min<std::uint64_t>(chunk_size, total_bytes - sent));
        std::size_t filled = 0;
        while (filled < size) {
            const std::size_t take =
                std::min(size - filled, message.size() - message_offset);
            std::memcpy(chunk.data() + filled, message.data() + message_offset, take);
            filled += take;
            message_offset += take;
            if (message_offset == message.size()) message_offset = 0;
        }
        const auto feed_start = std::chrono::steady_clock::now();
        decoder.feed({reinterpret_cast<const std::byte*>(chunk.data()), size});
        const auto feed_finish = std::chrono::steady_clock::now();
        decode_seconds += std::chrono::duration<double>(feed_finish - feed_start).count();
        sent += size;
    }
    const auto finish_start = std::chrono::steady_clock::now();
    const bufr::StreamReport report = decoder.finish();
    const auto finish_end = std::chrono::steady_clock::now();
    decode_seconds += std::chrono::duration<double>(finish_end - finish_start).count();
    const double wall_seconds =
        std::chrono::duration<double>(finish_end - wall_start).count();
    const double mb_per_second = static_cast<double>(total_bytes) / (1.0e6 * decode_seconds);
    const double mib_per_second =
        static_cast<double>(total_bytes) / (1024.0 * 1024.0 * decode_seconds);

    std::cout << "mode=" << (compressed ? "compressed" : "uncompressed")
              << " widths=";
    for (unsigned width : widths) std::cout << width << ',';
    std::cout << " message_bytes=" << message.size() << " repeats=" << repeats
              << " bytes=" << total_bytes << " chunk=" << chunk_size << '\n';
    std::cout << "decode_seconds=" << decode_seconds << " wall_seconds=" << wall_seconds
              << " MB/s=" << mb_per_second << " MiB/s=" << mib_per_second << '\n';
    std::cout << "messages=" << sink.messages << " fields=" << sink.fields
              << " errors=" << sink.errors << " report_errors=" << report.errors.size()
              << " peak_rss_bytes=" << peak_rss_bytes() << '\n';
    if (sink.errors != 0 || report.status == bufr::StreamReport::Status::Failed) {
        std::cerr << "benchmark failed: " << sink.last_error << '\n';
        return 1;
    }
    return 0;
}
