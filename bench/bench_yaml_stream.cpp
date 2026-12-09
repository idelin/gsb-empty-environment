#include "yaml_stream.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>

namespace {

const char* kTemplate = R"(---
directive-marker: 1.2
name: gateway-orchestrator
enabled: true
replicas: 3
tags: [core, stream, c++20]
limits:
  cpu: "2"
  memory: 512Mi
routes:
  - id: ingest
    path: /v1/events
    methods: [POST, PUT]
    timeout: 250ms
  - id: dispatch
    path: /v1/tasks
    methods: [POST]
    upstream:
      host: broker.local
      port: 9092
config: {retries: 3, backoff: exponential, tls: {enabled: true, verify: false}}
description: |
  Incremental YAML stream state machine.
  It preserves precise spans and chunk-independent events.
folded: >
  Long configuration text is folded
  across ordinary physical lines.
anchor: &base
  version: 1
  mode: strict
copy: *base
quoted: "escape:\n\tunicode:\u2728\x41"
single: 'it''s a streamed value'
...
)";

struct Counters {
    std::uint64_t events = 0;
    std::uint64_t scalar_bytes = 0;
};

} // namespace

int main(int argc, char** argv) {
    std::uint64_t target_bytes = 256ULL * 1024ULL * 1024ULL;
    std::size_t block_size = 64U * 1024U;
    if (argc >= 2) target_bytes = static_cast<std::uint64_t>(std::strtoull(argv[1], nullptr, 10));
    if (argc >= 3) block_size = static_cast<std::size_t>(std::strtoull(argv[2], nullptr, 10));
    if (block_size == 0) block_size = 1;
    const bool null_sink = argc >= 4 && std::string_view(argv[3]) == "null";

    const std::size_t template_size = std::string_view(kTemplate).size();
    const std::size_t copies_per_block = std::max<std::size_t>(1, block_size / template_size);
    const std::size_t exact_block_size = copies_per_block * template_size;
    std::string block;
    block.reserve(exact_block_size);
    for (std::size_t copy = 0; copy < copies_per_block; ++copy) block += kTemplate;

    std::uint64_t block_count = target_bytes / exact_block_size;
    if (block_count == 0) block_count = 1;

    Counters counters;
    std::unique_ptr<yamlstream::Parser> parser;
    if (null_sink) {
        parser = std::make_unique<yamlstream::Parser>();
    } else {
        parser = std::make_unique<yamlstream::Parser>([&](const yamlstream::Event& event) {
            ++counters.events;
            counters.scalar_bytes += event.value.size();
        });
    }

    const auto start = std::chrono::steady_clock::now();
    std::uint64_t fed = 0;
    for (std::uint64_t block_index = 0; block_index < block_count; ++block_index) {
        if (!parser->feed(block)) {
            const auto& error = parser->error();
            std::fprintf(stderr, "parse error %s at offset %llu line %u column %u: %s\n",
                         yamlstream::error_code_name(error.code),
                         static_cast<unsigned long long>(error.at.offset), error.at.line,
                         error.at.column, error.message.c_str());
            return 1;
        }
        fed += exact_block_size;
    }
    if (!parser->finish()) {
        const auto& error = parser->error();
        std::fprintf(stderr, "finish error %s at offset %llu: %s\n",
                     yamlstream::error_code_name(error.code),
                     static_cast<unsigned long long>(error.at.offset), error.message.c_str());
        return 1;
    }
    const auto end = std::chrono::steady_clock::now();
    const double seconds = std::chrono::duration<double>(end - start).count();
    const double mib = static_cast<double>(fed) / (1024.0 * 1024.0);
    const double mib_per_second = mib / seconds;
    std::printf("bytes=%llu seconds=%.6f MiB/s=%.2f MB/s=%.2f events=%llu scalar_bytes=%llu\n",
                static_cast<unsigned long long>(fed), seconds, mib_per_second,
                static_cast<double>(fed) / seconds / 1'000'000.0,
                static_cast<unsigned long long>(counters.events),
                static_cast<unsigned long long>(counters.scalar_bytes));
    const double bytes_per_second = static_cast<double>(fed) / seconds;
    std::printf("decimal MB/s=%.2f\n", bytes_per_second / 1'000'000.0);
    return bytes_per_second >= 200'000'000.0 ? 0 : 2;
}
