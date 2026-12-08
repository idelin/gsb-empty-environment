#include "../tests/gguf_support.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <vector>

#include <sys/resource.h>

using namespace gguf_stream_test;
using gguf_stream::Config;

namespace {

uint64_t fnv1a64_byte(uint64_t hash, uint8_t value) {
    hash ^= value;
    return hash * 1099511628211ULL;
}

struct StressHandler final : gguf_stream::EventHandler, gguf_stream::TensorLayoutSource {
    gguf_stream::TensorLayoutEntry entry{};
    bool has_layout = false;
    bool completed = false;
    uint64_t payload_hash = 0;
    uint64_t payload_bytes = 0;
    gguf_stream::ValidationReport report{};

    const gguf_stream::TensorLayoutEntry* tensor_layout(uint64_t) const override {
        return has_layout ? &entry : nullptr;
    }

    void on_tensor_info(const gguf_stream::TensorInfo& info) override {
        entry.index = info.index;
        entry.ndims = info.ndims;
        for (size_t i = 0; i < info.dims.size() && i < entry.dims.size(); ++i) {
            entry.dims[i] = info.dims[i];
        }
        entry.ggml_type = info.ggml_type;
        entry.offset = info.offset;
        entry.payload_bytes = info.payload_bytes;
        entry.size_known = info.size_known;
        has_layout = true;
    }

    void on_tensor_payload_end(const gguf_stream::PayloadEndInfo& info) override {
        payload_hash = info.fnv1a64;
        payload_bytes = info.bytes;
    }

    void on_complete(const gguf_stream::ValidationReport& report_value) override {
        completed = true;
        report = report_value;
    }
};

}  // namespace

int main(int argc, char** argv) {
    uint64_t total_bytes = argc > 1 ? std::strtoull(argv[1], nullptr, 10) : 256ULL << 20;
    size_t chunk_bytes = static_cast<size_t>(argc > 2 ? std::strtoull(argv[2], nullptr, 10)
                                                       : 65536ULL);
    uint32_t alignment = static_cast<uint32_t>(argc > 3 ? std::strtoul(argv[3], nullptr, 10)
                                                          : 32UL);
    if (chunk_bytes == 0) chunk_bytes = 4096;
    total_bytes -= total_bytes % 4;  // One F32 dimension.
    if (total_bytes == 0) total_bytes = 4;

    Config config;
    config.alignment = alignment;
    config.honor_metadata_alignment = false;

    BinaryWriter header_writer;
    header_writer.u32(gguf_stream::kGgufMagic);
    header_writer.u32(3);
    header_writer.u64(1);  // tensor count
    header_writer.u64(0);  // metadata count
    header_writer.string("stream.weight");
    header_writer.u32(1);
    header_writer.u64(total_bytes / 4);
    header_writer.u32(0);  // F32
    header_writer.u64(0);  // offset relative to data section

    InputBytes header = std::move(header_writer.data);
    const size_t padding = (alignment - static_cast<uint32_t>(header.size() % alignment)) %
                           alignment;
    header.insert(header.end(), padding, std::byte{0});

    StressHandler handler;
    gguf_stream::Parser parser(config, handler, &handler);
    if (parser.feed(header) == gguf_stream::Status::Failed ||
        parser.error().code != gguf_stream::ErrorCode::None) {
        std::cerr << "header parse failed code=" << static_cast<int>(parser.error().code)
                  << " offset=" << parser.error().offset << '\n';
        return 1;
    }

    std::vector<std::byte> chunk(chunk_bytes);
    uint64_t fed = 0;
    uint64_t expected_hash = 0xcbf29ce484222325ULL;
    while (fed < total_bytes) {
        const size_t count = static_cast<size_t>(
            std::min<uint64_t>(static_cast<uint64_t>(chunk.size()), total_bytes - fed));
        for (size_t i = 0; i < count; ++i) {
            const uint64_t index = fed + static_cast<uint64_t>(i);
            const uint8_t value = static_cast<uint8_t>((index * 31u + 9u) & 0xFFu);
            chunk[i] = static_cast<std::byte>(value);
            expected_hash = fnv1a64_byte(expected_hash, value);
        }

        const std::span<const std::byte> view{chunk.data(), count};
        const gguf_stream::Status status = parser.feed(view);
        fed += count;
        if (status == gguf_stream::Status::Failed ||
            parser.error().code != gguf_stream::ErrorCode::None) {
            std::cerr << "payload parse failed at fed=" << fed
                      << " code=" << static_cast<int>(parser.error().code)
                      << " offset=" << parser.error().offset << '\n';
            return 1;
        }
    }

    const gguf_stream::Status finish_status = parser.finish();
    if (finish_status != gguf_stream::Status::Complete || !handler.completed ||
        handler.payload_bytes != total_bytes || handler.payload_hash != expected_hash) {
        std::cerr << "stress validation failed finish=" << static_cast<int>(finish_status)
                  << " completed=" << handler.completed
                  << " payload_bytes=" << handler.payload_bytes
                  << " expected=" << total_bytes
                  << " hash=" << handler.payload_hash << '/' << expected_hash << '\n';
        return 1;
    }

    struct rusage usage {};
    getrusage(RUSAGE_SELF, &usage);
#if defined(__APPLE__)
    const uint64_t max_rss_kib = static_cast<uint64_t>(usage.ru_maxrss) / 1024ULL;
#else
    const uint64_t max_rss_kib = static_cast<uint64_t>(usage.ru_maxrss);
#endif

    std::cout << "stress passed bytes=" << total_bytes << " chunk=" << chunk_bytes
              << " alignment=" << alignment << " parser_size=" << sizeof(gguf_stream::Parser)
              << " max_rss_kib=" << max_rss_kib << " fnv1a64=" << expected_hash << '\n';
    return 0;
}
