// Streaming memory/throughput stress: feeds a multi-gigabyte generated TAR
// stream in small chunks without ever materializing the archive or payload.
//
// Usage: tar_stress [--bytes N] [--chunk N] [--rss-limit-mb N]

#include "tar_stream/tar_stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#if defined(__APPLE__)
#include <sys/resource.h>
#endif
#if defined(__linux__)
#include <sys/resource.h>
#endif

using namespace tarstream;

namespace {

std::uint64_t fnv1a64(const std::uint8_t* data, std::size_t length, std::uint64_t hash) {
    for (std::size_t i = 0; i < length; ++i) {
        hash ^= data[i];
        hash *= 0x100000001b3ULL;
    }
    return hash;
}

void buildHeader(std::uint8_t header[BLOCK_SIZE], std::uint64_t size) {
    std::memset(header, 0, BLOCK_SIZE);
    auto put_octal = [&](std::size_t offset, std::size_t length, std::uint64_t value) {
        char digits[32];
        int count = 0;
        std::uint64_t v = value;
        do {
            digits[count++] = static_cast<char>('0' + (v & 7u));
            v >>= 3;
        } while (v != 0);
        std::size_t data_length = length - 1;  // last byte is the NUL terminator
        std::size_t start = data_length - static_cast<std::size_t>(count);
        std::memset(header + offset, '0', start);
        for (int i = 0; i < count; ++i)
            header[offset + start + static_cast<std::size_t>(i)] =
                digits[count - 1 - i];
        header[offset + length - 1] = '\0';
    };
    const char* name = "big-model-snapshot.bin";
    std::memcpy(header, name, std::strlen(name));
    put_octal(100, 8, 0644);
    put_octal(108, 8, 0);
    put_octal(116, 8, 0);
    put_octal(124, 12, size);
    put_octal(136, 12, 0);
    std::memset(header + CHECKSUM_OFFSET, ' ', CHECKSUM_LENGTH);
    header[156] = '0';
    std::memcpy(header + 257, "ustar\0", 6);
    header[263] = '0';
    header[264] = '0';
    const char* uname = "distribution-host";
    std::memcpy(header + 265, uname, std::strlen(uname));
    std::uint64_t sum = 0;
    for (std::size_t i = 0; i < BLOCK_SIZE; ++i) sum += header[i];
    char checksum[8]{};
    std::snprintf(checksum, sizeof(checksum), "%06o", static_cast<unsigned>(sum));
    checksum[7] = ' ';
    std::memcpy(header + CHECKSUM_OFFSET, checksum, 8);
}

class HashHandler : public Handler {
public:
    std::uint64_t bytes = 0;
    std::uint64_t hash = 0xcbf29ce484222325ULL;
    std::size_t entries = 0;

    void on_entry(const EntryInfo& entry) override {
        ++entries;
        std::cout << "entry: " << entry.name << " size=" << entry.size << '\n';
    }
    void on_data(const DataSlice& slice) override {
        bytes += slice.bytes.size();
        hash = fnv1a64(slice.bytes.data(), slice.bytes.size(), hash);
    }
    void on_end() override { std::cout << "end-of-archive marker reached\n"; }
};

std::uint64_t maxRssMb() {
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) != 0) return 0;
#if defined(__APPLE__)
    return static_cast<std::uint64_t>(usage.ru_maxrss) / (1024ULL * 1024ULL);
#else
    return static_cast<std::uint64_t>(usage.ru_maxrss) / 1024ULL;
#endif
}

}  // namespace

int main(int argc, char** argv) {
    std::uint64_t bytes = 64ULL * 1024ULL * 1024ULL;
    std::size_t chunk = 65536;
    std::uint64_t rss_limit_mb = 128;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        auto next = [&]() -> std::string {
            if (i + 1 >= argc) throw std::runtime_error("missing value for " + arg);
            return argv[++i];
        };
        if (arg == "--bytes") bytes = std::stoull(next());
        else if (arg == "--chunk") chunk = static_cast<std::size_t>(std::stoull(next()));
        else if (arg == "--rss-limit-mb") rss_limit_mb = std::stoull(next());
        else if (arg == "--help") {
            std::cout << "usage: tar_stress [--bytes N] [--chunk N] [--rss-limit-mb N]\n";
            return 0;
        } else {
            std::cerr << "unknown argument: " << arg << '\n';
            return 2;
        }
    }

    HashHandler handler;
    Parser parser(handler);

    std::uint8_t header[BLOCK_SIZE];
    buildHeader(header, bytes);
    if (!parser.feed(header, BLOCK_SIZE)) {
        std::cerr << parser.last_error().to_string() << '\n';
        return 1;
    }

    std::vector<std::uint8_t> buffer(chunk);
    std::uint64_t oracle_hash = 0xcbf29ce484222325ULL;
    std::uint64_t produced = 0;
    auto start = std::chrono::steady_clock::now();

    while (produced < bytes) {
        std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(chunk, bytes - produced));
        for (std::size_t i = 0; i < take; ++i) {
            std::uint64_t offset = produced + i;
            buffer[i] = static_cast<std::uint8_t>((offset * 131u + (offset >> 7) * 17u + 0x5A) & 0xFFu);
        }
        oracle_hash = fnv1a64(buffer.data(), take, oracle_hash);
        if (!parser.feed(buffer.data(), take)) {
            std::cerr << parser.last_error().to_string() << '\n';
            return 1;
        }
        produced += take;
    }

    // Block rounding padding (bytes is chosen multiple of 512 by callers; pad anyway).
    std::size_t padding = static_cast<std::size_t>((BLOCK_SIZE - bytes % BLOCK_SIZE) % BLOCK_SIZE);
    std::vector<std::uint8_t> zeros(padding, 0);
    if (padding != 0 && !parser.feed(zeros.data(), padding)) {
        std::cerr << parser.last_error().to_string() << '\n';
        return 1;
    }

    std::uint8_t zero_block[BLOCK_SIZE]{};
    parser.feed(zero_block, BLOCK_SIZE);
    parser.feed(zero_block, BLOCK_SIZE);
    if (!parser.finish()) {
        std::cerr << parser.last_error().to_string() << '\n';
        return 1;
    }
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                       std::chrono::steady_clock::now() - start)
                       .count();
    std::uint64_t rss_mb = maxRssMb();
    double seconds = static_cast<double>(elapsed) / 1000.0;
    std::cout << "stress OK bytes=" << bytes << " chunk=" << chunk
              << " elapsed_ms=" << elapsed << " throughput_mib_s="
              << (seconds > 0 ? static_cast<double>(bytes) / (1024.0 * 1024.0) / seconds : 0.0)
              << " rss_max_mb=" << rss_mb << '\n';

    bool ok = handler.bytes == bytes && handler.hash == oracle_hash && handler.entries == 1;
    if (!ok) {
        std::cerr << "payload verification failed: delivered=" << handler.bytes
                  << " expected=" << bytes << " hash=" << handler.hash
                  << " oracle=" << oracle_hash << " entries=" << handler.entries << '\n';
        return 1;
    }
#if !defined(__SANITIZE_ADDRESS__) && !defined(__SANITIZE_UNDEFINED__)
    if (rss_mb > rss_limit_mb) {
        std::cerr << "RSS " << rss_mb << " MiB exceeds limit " << rss_limit_mb
                  << " MiB (payload buffering regression?)\n";
        return 1;
    }
#else
    std::cout << "sanitizer build: skipping RSS limit assertion\n";
#endif
    return 0;
}
