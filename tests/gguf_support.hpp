#pragma once

#include "gguf_stream/parser.hpp"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <map>
#include <string>
#include <vector>

namespace gguf_stream_test {

using InputBytes = std::vector<std::byte>;

class BinaryWriter {
public:
    std::vector<std::byte> data;

    void u8(uint8_t value) {
        data.push_back(static_cast<std::byte>(value));
    }

    void u16(uint16_t value) {
        for (int shift = 0; shift < 16; shift += 8) {
            u8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void u32(uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            u8(static_cast<uint8_t>((value >> shift) & 0xFFu));
        }
    }

    void u64(uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            u8(static_cast<uint8_t>((value >> shift) & 0xFFULL));
        }
    }

    void bytes(const void* pointer, size_t size) {
        const auto* begin = static_cast<const std::byte*>(pointer);
        data.insert(data.end(), begin, begin + size);
    }

    void raw(std::span<const std::byte> value) {
        data.insert(data.end(), value.begin(), value.end());
    }

    void string(std::string_view value) {
        u64(static_cast<uint64_t>(value.size()));
        bytes(value.data(), value.size());
    }

    void f32(float value) {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }

    std::vector<std::byte> take() && { return std::move(data); }
};

inline uint64_t align_up_u64(uint64_t value, uint32_t alignment) {
    const uint64_t mask = static_cast<uint64_t>(alignment) - 1;
    return (value + mask) & ~mask;
}

inline std::string hex(std::span<const std::byte> value) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(value.size() * 2);
    for (size_t i = 0; i < value.size(); ++i) {
        const auto byte = static_cast<uint8_t>(value[i]);
        result[i * 2] = digits[byte >> 4];
        result[i * 2 + 1] = digits[byte & 0x0F];
    }
    return result;
}

inline std::string hex_text(std::span<const char> value) {
    return hex(std::span<const std::byte>{
        reinterpret_cast<const std::byte*>(value.data()), value.size()});
}

inline const char* slot_name(gguf_stream::StringSlot slot) {
    switch (slot) {
        case gguf_stream::StringSlot::MetadataKey: return "key";
        case gguf_stream::StringSlot::MetadataString: return "mstring";
        case gguf_stream::StringSlot::ArrayString: return "astring";
        case gguf_stream::StringSlot::TensorName: return "tname";
    }
    return "?";
}

inline const char* type_name(gguf_stream::ValueType type) {
    switch (type) {
        case gguf_stream::ValueType::UInt8: return "u8";
        case gguf_stream::ValueType::Int8: return "i8";
        case gguf_stream::ValueType::UInt16: return "u16";
        case gguf_stream::ValueType::Int16: return "i16";
        case gguf_stream::ValueType::UInt32: return "u32";
        case gguf_stream::ValueType::Int32: return "i32";
        case gguf_stream::ValueType::Float32: return "f32";
        case gguf_stream::ValueType::Bool: return "bool";
        case gguf_stream::ValueType::String: return "string";
        case gguf_stream::ValueType::Array: return "array";
        case gguf_stream::ValueType::UInt64: return "u64";
        case gguf_stream::ValueType::Int64: return "i64";
        case gguf_stream::ValueType::Float64: return "f64";
    }
    return "unknown";
}

inline uint64_t fnv1a64(const std::vector<std::byte>& input) {
    uint64_t hash = 0xcbf29ce484222325ULL;
    for (std::byte raw : input) {
        hash ^= static_cast<uint8_t>(raw);
        hash *= 1099511628211ULL;
    }
    return hash;
}

struct TensorSpec {
    std::string name;
    std::vector<uint64_t> dims;
    uint32_t ggml_type = 0;
    std::vector<std::byte> payload;
    uint64_t offset = 0;
};

class GgufBuilder {
public:
    void set_alignment(uint32_t alignment) { alignment_ = alignment; }
    void set_version(uint32_t version) { version_ = version; }
    BinaryWriter& writer() { return writer_; }

    void begin(uint64_t metadata_count, uint64_t tensor_count) {
        writer_.u32(gguf_stream::kGgufMagic);
        writer_.u32(version_);
        writer_.u64(tensor_count);
        writer_.u64(metadata_count);
    }

    void add_tensor(TensorSpec tensor) {
        tensor.offset = next_offset_;
        tensors_.push_back(std::move(tensor));
        next_offset_ = align_up_u64(tensors_.back().offset + tensors_.back().payload.size(),
                                    alignment_);
    }

    InputBytes build() {
        for (const TensorSpec& tensor : tensors_) {
            writer_.string(tensor.name);
            writer_.u32(static_cast<uint32_t>(tensor.dims.size()));
            for (uint64_t dimension : tensor.dims) {
                writer_.u64(dimension);
            }
            writer_.u32(tensor.ggml_type);
            writer_.u64(tensor.offset);
        }

        InputBytes output = std::move(writer_.data);
        const size_t header_end = output.size();
        const size_t data_start = static_cast<size_t>(
            align_up_u64(static_cast<uint64_t>(header_end), alignment_));
        output.resize(data_start, std::byte{0});

        uint64_t data_cursor = 0;
        for (const TensorSpec& tensor : tensors_) {
            if (tensor.offset < data_cursor) {
                return {};
            }
            output.insert(output.end(), static_cast<size_t>(tensor.offset - data_cursor),
                          std::byte{0});
            output.insert(output.end(), tensor.payload.begin(), tensor.payload.end());
            data_cursor = tensor.offset + static_cast<uint64_t>(tensor.payload.size());
        }
        return output;
    }

    uint32_t alignment() const { return alignment_; }

private:
    BinaryWriter writer_;
    std::vector<TensorSpec> tensors_;
    uint32_t alignment_ = gguf_stream::kDefaultAlignment;
    uint32_t version_ = 3;
    uint64_t next_offset_ = 0;
};

class Recorder : public gguf_stream::EventHandler, public gguf_stream::TensorLayoutSource {
public:
    std::vector<std::string> events;
    std::vector<gguf_stream::TensorLayoutEntry> layout;
    std::vector<gguf_stream::PaddingInfo> padding_infos;
    std::map<uint64_t, uint64_t> payload_end_hash;
    bool completed = false;
    gguf_stream::ValidationReport report{};
    uint32_t alignment_events = 0;

    const gguf_stream::TensorLayoutEntry* tensor_layout(uint64_t index) const override {
        return index < layout.size() ? &layout[index] : nullptr;
    }

    void on_header(const gguf_stream::HeaderInfo& info) override {
        events.push_back("header version=" + std::to_string(info.version) +
                         " tensors=" + std::to_string(info.tensor_count) +
                         " metadata=" + std::to_string(info.metadata_count) +
                         " end=" + std::to_string(info.header_end_offset));
    }

    void on_string_begin(const gguf_stream::StringBeginInfo& info) override {
        events.push_back(std::string("string-begin ") + slot_name(info.slot) +
                         " owner=" + std::to_string(info.owner_index) +
                         " length=" + std::to_string(info.declared_length));
    }

    void on_string_data(const gguf_stream::StringDataInfo& info) override {
        events.push_back(std::string("string-data ") + slot_name(info.slot) +
                         " owner=" + std::to_string(info.owner_index) +
                         " chunk=" + std::to_string(info.chunk_index) +
                         " last=" + (info.last ? "1" : "0") +
                         " len=" + std::to_string(info.data.size()) +
                         " hex=" + hex_text(info.data));
    }

    void on_string_end(const gguf_stream::StringEndInfo& info) override {
        events.push_back(std::string("string-end ") + slot_name(info.slot) +
                         " owner=" + std::to_string(info.owner_index) +
                         " length=" + std::to_string(info.length));
    }

    void on_value_type(const gguf_stream::ValueTypeInfo& info) override {
        events.push_back("value-type index=" + std::to_string(info.metadata_index) +
                         " type=" + std::to_string(static_cast<uint32_t>(info.type)) +
                         " name=" + type_name(info.type));
    }

    void on_scalar(const gguf_stream::ScalarInfo& info) override {
        events.push_back("scalar metadata=" + std::to_string(info.metadata_index) +
                         " element=" + std::to_string(info.element_index) +
                         " type=" + type_name(info.type) +
                         " bits=" + std::to_string(info.bits));
    }

    void on_array_begin(const gguf_stream::ArrayBeginInfo& info) override {
        events.push_back("array-begin metadata=" + std::to_string(info.metadata_index) +
                         " depth=" + std::to_string(info.depth) +
                         " type=" + type_name(info.element_type) +
                         " length=" + std::to_string(info.length));
    }

    void on_array_end(const gguf_stream::ArrayEndInfo& info) override {
        events.push_back("array-end metadata=" + std::to_string(info.metadata_index) +
                         " depth=" + std::to_string(info.depth) +
                         " length=" + std::to_string(info.length));
    }

    void on_alignment_changed(const gguf_stream::AlignmentInfo& info) override {
        ++alignment_events;
        events.push_back("alignment-changed value=" + std::to_string(info.alignment) +
                         " metadata=" + std::to_string(info.metadata_index));
    }

    void on_tensor_info(const gguf_stream::TensorInfo& info) override {
        std::string dimensions;
        for (size_t i = 0; i < info.dims.size(); ++i) {
            if (i) dimensions += ",";
            dimensions += std::to_string(info.dims[i]);
        }
        events.push_back("tensor-info index=" + std::to_string(info.index) +
                         " name-length=" + std::to_string(info.name_length) +
                         " ndims=" + std::to_string(info.ndims) +
                         " dims=[" + dimensions + "]" +
                         " type=" + std::to_string(info.ggml_type) +
                         " offset=" + std::to_string(info.offset) +
                         " bytes=" + std::to_string(info.payload_bytes) +
                         " known=" + (info.size_known ? "1" : "0"));

        gguf_stream::TensorLayoutEntry entry;
        entry.index = info.index;
        entry.ndims = info.ndims;
        for (size_t i = 0; i < info.dims.size() && i < entry.dims.size(); ++i) {
            entry.dims[i] = info.dims[i];
        }
        entry.ggml_type = info.ggml_type;
        entry.offset = info.offset;
        entry.payload_bytes = info.payload_bytes;
        entry.size_known = info.size_known;
        layout.push_back(entry);
    }

    void on_padding(const gguf_stream::PaddingInfo& info) override {
        padding_infos.push_back(info);
        events.push_back("padding location=" +
                         std::to_string(static_cast<uint32_t>(info.location)) +
                         " tensor=" + std::to_string(info.tensor_index) +
                         " start=" + std::to_string(info.start_offset) +
                         " data-cursor=" + std::to_string(info.data_relative_offset) +
                         " length=" + std::to_string(info.length) +
                         " alignment=" + std::to_string(info.alignment) +
                         " zero=" + (info.all_zero ? "1" : "0") +
                         " hash=" + hex(std::span<const std::byte>{
                             reinterpret_cast<const std::byte*>(&info.fnv1a64),
                             sizeof(info.fnv1a64)}));
    }

    void on_tensor_payload_start(const gguf_stream::PayloadStartInfo& info) override {
        events.push_back("payload-start tensor=" + std::to_string(info.tensor_index) +
                         " offset=" + std::to_string(info.offset) +
                         " bytes=" + std::to_string(info.bytes) +
                         " type=" + std::to_string(info.ggml_type));
    }

    void on_tensor_data(const gguf_stream::PayloadDataInfo& info) override {
        events.push_back("payload-data tensor=" + std::to_string(info.tensor_index) +
                         " chunk=" + std::to_string(info.block_index) +
                         " len=" + std::to_string(info.data.size()) +
                         " hash=" + std::to_string(info.fnv1a64) +
                         " hex=" + hex(info.data));
    }

    void on_tensor_payload_end(const gguf_stream::PayloadEndInfo& info) override {
        payload_end_hash[info.tensor_index] = info.fnv1a64;
        events.push_back("payload-end tensor=" + std::to_string(info.tensor_index) +
                         " bytes=" + std::to_string(info.bytes) +
                         " hash=" + std::to_string(info.fnv1a64));
    }

    void on_complete(const gguf_stream::ValidationReport& info) override {
        completed = true;
        report = info;
        events.push_back("complete consumed=" + std::to_string(info.bytes_consumed) +
                         " metadata=" + std::to_string(info.metadata_count) +
                         " tensors=" + std::to_string(info.tensor_count) +
                         " alignment=" + std::to_string(info.alignment) +
                         " padding=" + std::to_string(info.padding_bytes) +
                         " payload=" + std::to_string(info.payload_bytes));
    }
};

struct RunResult {
    gguf_stream::Status feed_status = gguf_stream::Status::NeedsData;
    gguf_stream::Status finish_status = gguf_stream::Status::NeedsData;
    gguf_stream::ParseError error;
    Recorder recorder;
    std::vector<std::string> events;
};

inline RunResult run_stream(const InputBytes& input,
                            const gguf_stream::Config& config,
                            const std::vector<size_t>& chunk_sizes = {}) {
    RunResult result;
    gguf_stream::Parser parser(config, result.recorder, &result.recorder);
    size_t position = 0;
    size_t plan_index = 0;
    while (position < input.size()) {
        size_t chunk_size = input.size() - position;
        if (!chunk_sizes.empty()) {
            chunk_size = chunk_sizes[plan_index++ % chunk_sizes.size()];
            chunk_size = std::min(chunk_size, input.size() - position);
            if (chunk_size == 0) {
                chunk_size = input.size() - position;
            }
        }
        const std::span<const std::byte> chunk{input.data() + position, chunk_size};
        result.feed_status = parser.feed(chunk);
        position += chunk_size;
        if (result.feed_status == gguf_stream::Status::Failed) {
            break;
        }
    }
    result.finish_status = parser.finish();
    result.error = parser.error();
    result.events = result.recorder.events;
    return result;
}

class DeterministicRng {
public:
    explicit DeterministicRng(uint64_t seed) : state_(seed == 0 ? 0x9E3779B97F4A7C15ULL : seed) {}

    uint64_t next() {
        uint64_t z = (state_ += 0x9E3779B97F4A7C15ULL);
        z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
        z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
        return z ^ (z >> 31);
    }

    size_t below(size_t bound) {
        return static_cast<size_t>(next() % static_cast<uint64_t>(bound));
    }

private:
    uint64_t state_;
};

inline RunResult run_random_chunks(const InputBytes& input,
                                   const gguf_stream::Config& config,
                                   uint64_t seed) {
    RunResult result;
    gguf_stream::Parser parser(config, result.recorder, &result.recorder);
    DeterministicRng rng(seed);
    size_t position = 0;
    while (position < input.size()) {
        const size_t remaining = input.size() - position;
        const size_t chunk_size = std::min(remaining, size_t{1} + rng.below(128));
        const std::span<const std::byte> chunk{input.data() + position, chunk_size};
        result.feed_status = parser.feed(chunk);
        position += chunk_size;
        if (result.feed_status == gguf_stream::Status::Failed) {
            break;
        }
    }
    result.finish_status = parser.finish();
    result.error = parser.error();
    result.events = result.recorder.events;
    return result;
}

inline bool same_event_stream(const std::vector<std::string>& expected,
                              const std::vector<std::string>& actual,
                              std::string* first_difference = nullptr) {
    if (expected.size() != actual.size()) {
        if (first_difference) {
            *first_difference = "event count expected=" + std::to_string(expected.size()) +
                                " actual=" + std::to_string(actual.size());
        }
        return false;
    }
    for (size_t i = 0; i < expected.size(); ++i) {
        if (expected[i] != actual[i]) {
            if (first_difference) {
                *first_difference = "event " + std::to_string(i) + "\n expected: " + expected[i] +
                                    "\n actual:   " + actual[i];
            }
            return false;
        }
    }
    return true;
}

}  // namespace gguf_stream_test
