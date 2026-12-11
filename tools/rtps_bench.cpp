#include "rtps_stream/rtps_stream.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <span>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif

namespace {

using Bytes = std::vector<std::uint8_t>;

void appendU16(Bytes& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value & 0xffU));
    out.push_back(static_cast<std::uint8_t>((value >> 8) & 0xffU));
}

void appendU32(Bytes& out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<std::uint8_t>((value >> (8 * i)) & 0xffU));
    }
}

Bytes buildFrame(std::size_t payload_size) {
    constexpr std::size_t parameter_size = 12;  // one 8-byte parameter + sentinel
    const std::uint16_t data_body_size =
        static_cast<std::uint16_t>(20 + parameter_size + payload_size);

    Bytes frame;
    frame.insert(frame.end(), {'R', 'T', 'P', 'S'});
    frame.push_back(2);
    frame.push_back(5);
    frame.push_back(0);
    frame.push_back(1);
    for (int i = 0; i < 12; ++i) {
        frame.push_back(static_cast<std::uint8_t>(0x40 + i));
    }

    // INFO_TS: header + 8-byte timestamp.
    frame.push_back(0x09);
    frame.push_back(0x01);
    appendU16(frame, 8);
    appendU32(frame, 1723331305U);
    appendU32(frame, 123456789U);

    // DATA: LE, E|Q|D; fixed fields, one inline parameter, sentinel, payload.
    frame.push_back(0x15);
    frame.push_back(0x07);
    appendU16(frame, data_body_size);

    appendU16(frame, 0);              // extraFlags
    appendU16(frame, 16);             // octetsToInlineQos
    frame.insert(frame.end(), {0, 0, 1, 0xc1});  // readerId
    frame.insert(frame.end(), {0, 0, 1, 0xc2});  // writerId
    appendU32(frame, 0);              // writer SN high
    appendU32(frame, 1);              // writer SN low

    appendU16(frame, 0x002c);         // PID_USER_DATA
    appendU16(frame, 4);
    frame.insert(frame.end(), {1, 2, 3, 4});
    appendU16(frame, 0x0001);         // PID_SENTINEL
    appendU16(frame, 0);

    const std::size_t payload_offset = frame.size();
    frame.resize(payload_offset + payload_size);
    for (std::size_t i = 0; i < payload_size; ++i) {
        frame[payload_offset + i] = static_cast<std::uint8_t>((i * 37U + 11U) & 0xffU);
    }
    return frame;
}

class CountingHandler final : public rtps_stream::EventHandler {
public:
    std::uint64_t headers = 0;
    std::uint64_t submessages = 0;
    std::uint64_t parameters = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t errors = 0;
    std::uint64_t payload_checksum = 0xcbf29ce484222325ULL;

    void on_header(const rtps_stream::HeaderEvent&) override { ++headers; }
    void on_submessage_start(const rtps_stream::SubmessageEvent&) override { ++submessages; }
    void on_parameter(const rtps_stream::ParameterEvent&) override { ++parameters; }
    void on_payload_data(const rtps_stream::ByteChunkEvent& event) override {
        payload_bytes += event.size;
        const auto* data = reinterpret_cast<const std::uint8_t*>(event.data);
        for (std::size_t i = 0; i < event.size; ++i) {
            payload_checksum ^= data[i];
            payload_checksum *= 0x100000001b3ULL;
        }
    }
    void on_error(const rtps_stream::DecodeError&) override { ++errors; }
};

std::uint64_t parseUnsigned(const std::string& text, std::uint64_t fallback) {
    if (text.empty()) {
        return fallback;
    }
    return static_cast<std::uint64_t>(std::stoull(text));
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t target_bytes = 256ULL * 1024ULL * 1024ULL;
    std::size_t chunk_size = 64U * 1024U;
    std::uint64_t require_mbps = 0;
    std::size_t payload_size = 59000;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        auto nextValue = [&]() -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << argument << '\n';
                std::exit(2);
            }
            return argv[++i];
        };
        if (argument == "--bytes") {
            target_bytes = parseUnsigned(nextValue(), target_bytes);
        } else if (argument == "--chunk") {
            chunk_size = static_cast<std::size_t>(parseUnsigned(nextValue(), chunk_size));
        } else if (argument == "--payload") {
            payload_size = static_cast<std::size_t>(parseUnsigned(nextValue(), payload_size));
        } else if (argument == "--require-mbps") {
            require_mbps = parseUnsigned(nextValue(), require_mbps);
        } else if (argument == "-h" || argument == "--help") {
            std::cout << "Usage: rtps_bench [--bytes N] [--chunk N] [--payload N] "
                         "[--require-mbps M]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << argument << '\n';
            return 2;
        }
    }

    if (chunk_size == 0) {
        chunk_size = 1;
    }
    if (payload_size > 60000) {
        std::cerr << "payload must leave room for RTPS submessage header fields\n";
        return 2;
    }

    const Bytes frame = buildFrame(payload_size);
    const std::uint64_t frame_count = std::max<std::uint64_t>(1, target_bytes / frame.size());
    const std::uint64_t total_bytes = frame_count * frame.size();

    CountingHandler handler;
    rtps_stream::Decoder decoder(handler);

    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t frame_index = 0; frame_index < frame_count; ++frame_index) {
        for (std::size_t offset = 0; offset < frame.size(); offset += chunk_size) {
            const std::size_t size = std::min(chunk_size, frame.size() - offset);
            decoder.feed(std::span<const std::byte>(
                reinterpret_cast<const std::byte*>(frame.data() + offset), size));
        }
    }
    const rtps_stream::FinishReport report = decoder.finish();
    const auto stop = std::chrono::steady_clock::now();
    const double elapsed_seconds =
        std::chrono::duration<double>(stop - start).count();

    const double mb_per_second = static_cast<double>(total_bytes) / (1'000'000.0 * elapsed_seconds);
    const double mib_per_second =
        static_cast<double>(total_bytes) / (1024.0 * 1024.0 * elapsed_seconds);

    std::uint64_t max_rss = 0;
#if defined(__APPLE__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        max_rss = static_cast<std::uint64_t>(usage.ru_maxrss);
    }
#endif

    std::cout << "rtps_bench frames=" << frame_count << " frame_bytes=" << frame.size()
              << " total_bytes=" << total_bytes << " chunk=" << chunk_size << '\n';
    std::cout << "decode status=" << rtps_stream::toString(report.status)
              << " headers=" << handler.headers << " submessages=" << handler.submessages
              << " parameters=" << handler.parameters << " payload_bytes=" << handler.payload_bytes
              << " errors=" << handler.errors
              << " payload_checksum=" << handler.payload_checksum << '\n';
    std::cout << "elapsed_seconds=" << elapsed_seconds
              << " throughput_MB/s=" << mb_per_second
              << " throughput_MiB/s=" << mib_per_second << '\n';
    if (max_rss != 0) {
        std::cout << "max_rss_bytes=" << max_rss << " (macOS ru_maxrss is bytes)\n";
    }

    if (report.status != rtps_stream::FinishStatus::Complete || handler.errors != 0) {
        std::cerr << "benchmark stream did not decode cleanly\n";
        return 3;
    }
    if (require_mbps != 0 && mb_per_second < static_cast<double>(require_mbps)) {
        std::cerr << "throughput below required " << require_mbps << " MB/s\n";
        return 4;
    }
    return 0;
}
