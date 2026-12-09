#include "yaml_stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    std::uint64_t target_bytes = 256ULL * 1024ULL * 1024ULL;
    if (argc > 1) target_bytes = std::strtoull(argv[1], nullptr, 10);

    std::string block;
    block.reserve(256ULL * 1024ULL);
    for (std::uint64_t index = 0; index < 16384; ++index) {
        char key[32];
        char value[96];
        std::snprintf(key, sizeof(key), "route-%06llu",
                      static_cast<unsigned long long>(index));
        std::snprintf(value, sizeof(value),
                      "/v1/orchestration/tasks/%06llu?region=cn-east&retry=3",
                      static_cast<unsigned long long>(index));
        block += key;
        block += ": ";
        block += value;
        block.push_back('\n');
    }

    std::uint64_t events = 0;
    std::uint64_t scalar_bytes = 0;
    yamlstream::Parser parser([&](const yamlstream::Event& event) {
        ++events;
        scalar_bytes += event.value.size();
    });

    const std::uint64_t block_count = std::max<std::uint64_t>(1, target_bytes / block.size());
    const auto start = std::chrono::steady_clock::now();
    for (std::uint64_t block_index = 0; block_index < block_count; ++block_index) {
        if (!parser.feed(block)) {
            const auto& error = parser.error();
            std::fprintf(stderr, "parse error %s at %llu: %s\n",
                         yamlstream::error_code_name(error.code),
                         static_cast<unsigned long long>(error.at.offset),
                         error.message.c_str());
            return 1;
        }
    }
    if (!parser.finish()) {
        const auto& error = parser.error();
        std::fprintf(stderr, "finish error %s: %s\n",
                     yamlstream::error_code_name(error.code), error.message.c_str());
        return 1;
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    const std::uint64_t fed = block_count * block.size();
    const double mbps = static_cast<double>(fed) / seconds / 1'000'000.0;
    std::printf("throughput bytes=%llu block=%zu seconds=%.6f MB/s=%.2f events=%llu "
                "scalar_bytes=%llu\n",
                static_cast<unsigned long long>(fed), block.size(), seconds, mbps,
                static_cast<unsigned long long>(events),
                static_cast<unsigned long long>(scalar_bytes));
    return mbps >= 200.0 ? 0 : 2;
}
