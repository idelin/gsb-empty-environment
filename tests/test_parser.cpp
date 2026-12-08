#include "gguf_support.hpp"

#include <iostream>
#include <string>
#include <vector>

using namespace gguf_stream_test;
using gguf_stream::Config;
using gguf_stream::ErrorCode;
using gguf_stream::Status;
using gguf_stream::ValueType;

namespace {

int failures = 0;

#define CHECK(condition)                                                                      \
    do {                                                                                      \
        if (!(condition)) {                                                                  \
            std::cerr << "CHECK failed: " #condition " at " << __FILE__ << ":" << __LINE__ <<  \
                      '\n';                                                                   \
            ++failures;                                                                       \
        }                                                                                      \
    } while (0)

#define CHECK_CODE(result, expected)                                                           \
    do {                                                                                      \
        const auto& check_result = (result);                                                  \
        if (check_result.error.code != (expected) ||                                          \
            check_result.finish_status != Status::Failed) {                                   \
            std::cerr << "CHECK_CODE failed at " << __FILE__ << ":" << __LINE__               \
                      << " expected=" << static_cast<int>(expected)                            \
                      << " actual=" << static_cast<int>(check_result.error.code)               \
                      << " finish=" << static_cast<int>(check_result.finish_status) << '\n';   \
            ++failures;                                                                       \
        }                                                                                      \
    } while (0)

std::vector<std::byte> pattern_bytes(size_t size, uint8_t seed) {
    std::vector<std::byte> result(size);
    for (size_t i = 0; i < size; ++i) {
        result[i] = static_cast<std::byte>((static_cast<uint32_t>(i) * 31u + seed) & 0xFFu);
    }
    return result;
}

InputBytes make_baseline(uint32_t alignment, uint32_t metadata_alignment,
                         bool include_alignment_metadata) {
    GgufBuilder builder;
    builder.set_alignment(alignment);

    const uint64_t metadata_count = include_alignment_metadata ? 9 : 8;
    builder.begin(metadata_count, 2);
    BinaryWriter& writer = builder.writer();

    writer.string("general.architecture");
    writer.u32(static_cast<uint32_t>(ValueType::String));
    writer.string("llama");

    if (include_alignment_metadata) {
        writer.string("general.alignment");
        writer.u32(static_cast<uint32_t>(ValueType::UInt32));
        writer.u32(metadata_alignment);
    }

    writer.string("llama.context_length");
    writer.u32(static_cast<uint32_t>(ValueType::UInt32));
    writer.u32(4096);

    writer.string("test.flag");
    writer.u32(static_cast<uint32_t>(ValueType::Bool));
    writer.u8(1);

    writer.string("test.f32");
    writer.u32(static_cast<uint32_t>(ValueType::Float32));
    writer.f32(1.5f);

    writer.string("test.u64");
    writer.u32(static_cast<uint32_t>(ValueType::UInt64));
    writer.u64(0x123456789abcdef0ULL);

    writer.string("test.strings");
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u32(static_cast<uint32_t>(ValueType::String));
    writer.u64(3);
    writer.string("a");
    writer.string("bb");
    writer.string("\xe4\xb8\xad\xe6\x96\x87");  // "中文"

    writer.string("test.numbers");
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u32(static_cast<uint32_t>(ValueType::UInt32));
    writer.u64(3);
    writer.u32(10);
    writer.u32(20);
    writer.u32(30);

    writer.string("test.nested");
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u64(1);
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u64(1);
    writer.u32(static_cast<uint32_t>(ValueType::Array));
    writer.u64(1);
    writer.u32(static_cast<uint32_t>(ValueType::UInt8));
    writer.u64(3);
    writer.u8(1);
    writer.u8(2);
    writer.u8(3);

    TensorSpec first;
    first.name = "model.weight";
    first.dims = {2, 3};
    first.ggml_type = 0;
    first.payload = pattern_bytes(24, 1);
    builder.add_tensor(std::move(first));

    TensorSpec second;
    second.name = "model.bias";
    second.dims = {4};
    second.ggml_type = 0;
    second.payload = pattern_bytes(16, 2);
    builder.add_tensor(std::move(second));

    return builder.build();
}

InputBytes make_large_canonical_block_model() {
    GgufBuilder builder;
    builder.set_alignment(32);
    builder.begin(1, 1);
    BinaryWriter& writer = builder.writer();
    writer.string(std::string(2500, 'k'));
    writer.u32(static_cast<uint32_t>(ValueType::UInt32));
    writer.u32(7);

    TensorSpec tensor;
    tensor.name = "large.weight";
    tensor.dims = {3000};
    tensor.ggml_type = 0;
    tensor.payload = pattern_bytes(12000, 9);
    builder.add_tensor(std::move(tensor));
    return builder.build();
}

InputBytes make_deep_array_stream(uint32_t depth) {
    BinaryWriter writer;
    writer.u32(gguf_stream::kGgufMagic);
    writer.u32(3);
    writer.u64(0);  // tensor count
    writer.u64(1);  // metadata count
    writer.string("deep");
    writer.u32(static_cast<uint32_t>(ValueType::Array));

    for (uint32_t level = 1; level <= depth; ++level) {
        if (level < depth) {
            writer.u32(static_cast<uint32_t>(ValueType::Array));
            writer.u64(1);
        } else {
            writer.u32(static_cast<uint32_t>(ValueType::UInt8));
            writer.u64(3);
            writer.u8(1);
            writer.u8(2);
            writer.u8(3);
        }
    }

    InputBytes result = std::move(writer.data);
    while (result.size() % gguf_stream::kDefaultAlignment != 0) {
        result.push_back(std::byte{0});
    }
    return result;
}

InputBytes make_offset_model(uint64_t second_offset, uint32_t alignment = 32) {
    BinaryWriter writer;
    writer.u32(gguf_stream::kGgufMagic);
    writer.u32(3);
    writer.u64(2);
    writer.u64(0);

    writer.string("a");
    writer.u32(1);
    writer.u64(6);
    writer.u32(0);
    writer.u64(0);

    writer.string("b");
    writer.u32(1);
    writer.u64(4);
    writer.u32(0);
    writer.u64(second_offset);

    InputBytes result = std::move(writer.data);
    const size_t header_end = result.size();
    const size_t data_start = static_cast<size_t>(align_up_u64(header_end, alignment));
    result.resize(data_start, std::byte{0});

    const auto first_payload = pattern_bytes(24, 3);
    result.insert(result.end(), first_payload.begin(), first_payload.end());
    const uint64_t first_end = 24;
    if (second_offset >= first_end) {
        result.insert(result.end(),
                      static_cast<size_t>(second_offset - first_end), std::byte{0});
        const auto second_payload = pattern_bytes(16, 4);
        result.insert(result.end(), second_payload.begin(), second_payload.end());
    }
    return result;
}

bool custom_resolver(uint32_t type, std::span<const uint64_t> dims,
                     uint64_t& bytes) noexcept {
    if (type == 999 && dims.size() == 1 && dims[0] == 4) {
        bytes = 16;
        return true;
    }
    return gguf_stream::default_tensor_size(type, dims, bytes);
}

void test_baseline_equivalence() {
    const InputBytes model = make_baseline(32, 32, true);
    Config config;

    const RunResult one_shot = run_stream(model, config);
    CHECK(one_shot.finish_status == Status::Complete);
    CHECK(one_shot.error.code == ErrorCode::None);
    CHECK(one_shot.recorder.completed);
    if (one_shot.error.code != ErrorCode::None) {
        std::cerr << "baseline error code=" << static_cast<int>(one_shot.error.code)
                  << " offset=" << one_shot.error.offset
                  << " message=" << (one_shot.error.message ? one_shot.error.message : "(null)")
                  << " events=" << one_shot.events.size() << '\n';
        for (size_t i = one_shot.events.size() > 24 ? one_shot.events.size() - 24 : 0;
             i < one_shot.events.size(); ++i) {
            std::cerr << "  " << i << ": " << one_shot.events[i] << '\n';
        }
    }
    CHECK(one_shot.recorder.report.metadata_count == 9);
    CHECK(one_shot.recorder.report.tensor_count == 2);
    CHECK(one_shot.recorder.report.alignment == 32);
    CHECK(one_shot.recorder.report.payload_bytes == 40);
    const auto hash0 = one_shot.recorder.payload_end_hash.find(0);
    const auto hash1 = one_shot.recorder.payload_end_hash.find(1);
    CHECK(hash0 != one_shot.recorder.payload_end_hash.end());
    CHECK(hash1 != one_shot.recorder.payload_end_hash.end());
    if (hash0 != one_shot.recorder.payload_end_hash.end()) {
        CHECK(hash0->second == fnv1a64(pattern_bytes(24, 1)));
    }
    if (hash1 != one_shot.recorder.payload_end_hash.end()) {
        CHECK(hash1->second == fnv1a64(pattern_bytes(16, 2)));
    }

    const size_t fixed_sizes[] = {1, 2, 3, 5, 7, 16, 31, 64, 128};
    for (size_t chunk_size : fixed_sizes) {
        RunResult fragmented = run_stream(model, config, {chunk_size});
        CHECK(fragmented.finish_status == Status::Complete);
        CHECK(fragmented.error.code == ErrorCode::None);
        std::string difference;
        CHECK(same_event_stream(one_shot.events, fragmented.events, &difference));
        if (!difference.empty()) {
            std::cerr << "fixed chunk " << chunk_size << ": " << difference << '\n';
        }
    }

    for (uint64_t seed = 1; seed <= 40; ++seed) {
        RunResult fragmented = run_random_chunks(model, config, seed);
        CHECK(fragmented.finish_status == Status::Complete);
        CHECK(fragmented.error.code == ErrorCode::None);
        std::string difference;
        CHECK(same_event_stream(one_shot.events, fragmented.events, &difference));
        if (!difference.empty()) {
            std::cerr << "random seed " << seed << ": " << difference << '\n';
        }
    }

    const size_t cuts[] = {1, 2, 3, 17, 64, model.size() / 2, model.size() - 1};
    for (size_t cut : cuts) {
        if (cut == 0 || cut >= model.size()) continue;
        RunResult split = run_stream(model, config, {cut, model.size() - cut});
        CHECK(split.finish_status == Status::Complete);
        std::string difference;
        CHECK(same_event_stream(one_shot.events, split.events, &difference));
        if (!difference.empty()) {
            std::cerr << "split cut " << cut << ": " << difference << '\n';
        }
    }
}

void test_canonical_blocks_and_large_strings() {
    const InputBytes model = make_large_canonical_block_model();
    Config config;

    RunResult one_shot = run_stream(model, config);
    CHECK(one_shot.finish_status == Status::Complete);
    CHECK(one_shot.error.code == ErrorCode::None);
    CHECK(one_shot.recorder.layout.at(0).payload_bytes == 12000);
    CHECK(one_shot.recorder.report.payload_bytes == 12000);

    RunResult byte_by_byte = run_stream(model, config, {1});
    CHECK(byte_by_byte.finish_status == Status::Complete);
    std::string difference;
    CHECK(same_event_stream(one_shot.events, byte_by_byte.events, &difference));
    if (!difference.empty()) std::cerr << "large model: " << difference << '\n';

    RunResult random = run_random_chunks(model, config, 12345);
    CHECK(random.finish_status == Status::Complete);
    CHECK(same_event_stream(one_shot.events, random.events, &difference));
    if (!difference.empty()) std::cerr << "large random: " << difference << '\n';
}

void test_alignment_modes_and_padding_validation() {
    const InputBytes aligned16 = make_baseline(16, 16, true);

    Config forced16;
    forced16.alignment = 16;
    forced16.honor_metadata_alignment = false;
    RunResult forced = run_stream(aligned16, forced16);
    CHECK(forced.finish_status == Status::Complete);
    CHECK(forced.recorder.report.alignment == 16);
    RunResult forced_bytes = run_stream(aligned16, forced16, {1});
    std::string difference;
    CHECK(same_event_stream(forced.events, forced_bytes.events, &difference));
    if (!difference.empty()) std::cerr << "forced alignment: " << difference << '\n';

    Config metadata_driven;
    metadata_driven.alignment = 32;
    metadata_driven.honor_metadata_alignment = true;
    RunResult metadata_run = run_stream(aligned16, metadata_driven);
    CHECK(metadata_run.finish_status == Status::Complete);
    CHECK(metadata_run.recorder.report.alignment == 16);
    CHECK(metadata_run.recorder.alignment_events == 1);

    const InputBytes baseline32 = make_baseline(32, 32, true);
    RunResult valid = run_stream(baseline32, Config{});
    CHECK(valid.finish_status == Status::Complete);
    CHECK(valid.recorder.padding_infos.size() == 2);

    InputBytes bad_header_padding = baseline32;
    const auto& header_padding = valid.recorder.padding_infos.at(0);
    CHECK(header_padding.length > 0);
    bad_header_padding[header_padding.start_offset] = std::byte{0xAA};
    RunResult bad_header = run_stream(bad_header_padding, Config{});
    CHECK_CODE(bad_header, ErrorCode::PaddingByteMismatch);
    RunResult bad_header_bytes = run_stream(bad_header_padding, Config{}, {1});
    CHECK_CODE(bad_header_bytes, ErrorCode::PaddingByteMismatch);

    InputBytes bad_gap_padding = baseline32;
    const auto& gap_padding = valid.recorder.padding_infos.at(1);
    CHECK(gap_padding.location == gguf_stream::PaddingLocation::BetweenTensors);
    CHECK(gap_padding.length == 8);
    bad_gap_padding[gap_padding.start_offset] = std::byte{0x5A};
    RunResult bad_gap = run_stream(bad_gap_padding, Config{});
    CHECK_CODE(bad_gap, ErrorCode::PaddingByteMismatch);

    Config lenient_padding;
    lenient_padding.require_zero_padding = false;
    RunResult tolerated_padding = run_stream(bad_header_padding, lenient_padding);
    CHECK(tolerated_padding.finish_status == Status::Complete);
    CHECK(tolerated_padding.error.code == ErrorCode::None);
    CHECK(!tolerated_padding.recorder.padding_infos.at(0).all_zero);

    const InputBytes wide_gap_model = make_offset_model(64);
    Config lenient_offsets;
    lenient_offsets.strict_offsets = false;
    RunResult wide_gap = run_stream(wide_gap_model, lenient_offsets);
    CHECK(wide_gap.finish_status == Status::Complete);
    CHECK(wide_gap.error.code == ErrorCode::None);
    CHECK(wide_gap.recorder.report.payload_bytes == 40);
    CHECK(wide_gap.recorder.padding_infos.size() == 2);
    CHECK(wide_gap.recorder.padding_infos.at(1).length == 40);
}

void test_depth_and_count_limits() {
    const InputBytes depth16 = make_deep_array_stream(16);
    RunResult valid_depth = run_stream(depth16, Config{});
    CHECK(valid_depth.finish_status == Status::Complete);
    CHECK(valid_depth.error.code == ErrorCode::None);
    uint32_t begins = 0;
    uint32_t ends = 0;
    for (const std::string& event : valid_depth.events) {
        if (event.rfind("array-begin ", 0) == 0) ++begins;
        if (event.rfind("array-end ", 0) == 0) ++ends;
    }
    CHECK(begins == 16);
    CHECK(ends == 16);
    RunResult depth16_bytes = run_stream(depth16, Config{}, {1});
    CHECK(depth16_bytes.finish_status == Status::Complete);
    std::string difference;
    CHECK(same_event_stream(valid_depth.events, depth16_bytes.events, &difference));
    if (!difference.empty()) std::cerr << "depth16: " << difference << '\n';

    const InputBytes depth17 = make_deep_array_stream(17);
    RunResult too_deep = run_stream(depth17, Config{});
    CHECK_CODE(too_deep, ErrorCode::DepthExceeded);
    RunResult too_deep_bytes = run_stream(depth17, Config{}, {1});
    CHECK_CODE(too_deep_bytes, ErrorCode::DepthExceeded);

    BinaryWriter huge_array;
    huge_array.u32(gguf_stream::kGgufMagic);
    huge_array.u32(3);
    huge_array.u64(0);
    huge_array.u64(1);
    huge_array.string("huge");
    huge_array.u32(static_cast<uint32_t>(ValueType::Array));
    huge_array.u32(static_cast<uint32_t>(ValueType::UInt8));
    huge_array.u64(UINT64_MAX);
    RunResult huge = run_stream(std::move(huge_array.data), Config{});
    CHECK_CODE(huge, ErrorCode::ArrayLengthTooLarge);

    BinaryWriter huge_metadata;
    huge_metadata.u32(gguf_stream::kGgufMagic);
    huge_metadata.u32(3);
    huge_metadata.u64(0);
    huge_metadata.u64(UINT64_MAX);
    RunResult meta_count = run_stream(std::move(huge_metadata.data), Config{});
    CHECK_CODE(meta_count, ErrorCode::CountTooLarge);

    BinaryWriter huge_tensors;
    huge_tensors.u32(gguf_stream::kGgufMagic);
    huge_tensors.u32(3);
    huge_tensors.u64(UINT64_MAX);
    huge_tensors.u64(0);
    RunResult tensor_count = run_stream(std::move(huge_tensors.data), Config{});
    CHECK_CODE(tensor_count, ErrorCode::CountTooLarge);
}

void test_format_errors_and_boundaries() {
    const InputBytes baseline = make_baseline(32, 32, true);
    for (size_t cut = 0; cut <= 16; ++cut) {
        InputBytes prefix(baseline.begin(), baseline.begin() + static_cast<ptrdiff_t>(cut));
        RunResult truncated = run_stream(prefix, Config{});
        CHECK_CODE(truncated, ErrorCode::Truncated);
    }

    BinaryWriter bad_magic;
    bad_magic.u32(0x12345678u);
    CHECK_CODE(run_stream(std::move(bad_magic.data), Config{}), ErrorCode::BadMagic);

    BinaryWriter bad_version;
    bad_version.u32(gguf_stream::kGgufMagic);
    bad_version.u32(999);
    CHECK_CODE(run_stream(std::move(bad_version.data), Config{}),
              ErrorCode::UnsupportedVersion);

    BinaryWriter invalid_utf8;
    invalid_utf8.u32(gguf_stream::kGgufMagic);
    invalid_utf8.u32(3);
    invalid_utf8.u64(0);
    invalid_utf8.u64(1);
    invalid_utf8.u64(2);
    invalid_utf8.u8(0xFF);
    invalid_utf8.u8(0x80);
    CHECK_CODE(run_stream(std::move(invalid_utf8.data), Config{}), ErrorCode::InvalidUtf8);

    BinaryWriter bad_type;
    bad_type.u32(gguf_stream::kGgufMagic);
    bad_type.u32(3);
    bad_type.u64(0);
    bad_type.u64(1);
    bad_type.string("k");
    bad_type.u32(99);
    CHECK_CODE(run_stream(std::move(bad_type.data), Config{}), ErrorCode::InvalidValueType);

    BinaryWriter bad_alignment;
    bad_alignment.u32(gguf_stream::kGgufMagic);
    bad_alignment.u32(3);
    bad_alignment.u64(0);
    bad_alignment.u64(1);
    bad_alignment.string("general.alignment");
    bad_alignment.u32(static_cast<uint32_t>(ValueType::UInt32));
    bad_alignment.u32(3);
    CHECK_CODE(run_stream(std::move(bad_alignment.data), Config{}), ErrorCode::InvalidAlignment);

    BinaryWriter bad_alignment_type;
    bad_alignment_type.u32(gguf_stream::kGgufMagic);
    bad_alignment_type.u32(3);
    bad_alignment_type.u64(0);
    bad_alignment_type.u64(1);
    bad_alignment_type.string("general.alignment");
    bad_alignment_type.u32(static_cast<uint32_t>(ValueType::String));
    CHECK_CODE(run_stream(std::move(bad_alignment_type.data), Config{}),
              ErrorCode::InvalidAlignment);

    Config invalid_config;
    invalid_config.alignment = 3;
    RunResult bad_config = run_stream(baseline, invalid_config);
    CHECK_CODE(bad_config, ErrorCode::InvalidConfiguration);

    const InputBytes unaligned_offset_48 = make_offset_model(48);
    CHECK_CODE(run_stream(unaligned_offset_48, Config{}), ErrorCode::TensorOffsetAlignment);
    const InputBytes unaligned_offset = make_offset_model(33);
    CHECK_CODE(run_stream(unaligned_offset, Config{}), ErrorCode::TensorOffsetAlignment);
    const InputBytes noncontiguous_offset = make_offset_model(64);
    CHECK_CODE(run_stream(noncontiguous_offset, Config{}),
              ErrorCode::TensorOffsetDiscontinuity);
    const InputBytes good_offset = make_offset_model(32);
    RunResult good_offset_run = run_stream(good_offset, Config{});
    CHECK(good_offset_run.finish_status == Status::Complete);
    CHECK(good_offset_run.error.code == ErrorCode::None);

    BinaryWriter overflow_dims;
    overflow_dims.u32(gguf_stream::kGgufMagic);
    overflow_dims.u32(3);
    overflow_dims.u64(1);
    overflow_dims.u64(0);
    overflow_dims.string("overflow");
    overflow_dims.u32(4);
    for (int i = 0; i < 4; ++i) overflow_dims.u64(UINT64_MAX);
    overflow_dims.u32(0);
    overflow_dims.u64(0);
    CHECK_CODE(run_stream(std::move(overflow_dims.data), Config{}),
              ErrorCode::TensorSizeOverflow);

    BinaryWriter too_many_dims;
    too_many_dims.u32(gguf_stream::kGgufMagic);
    too_many_dims.u32(3);
    too_many_dims.u64(1);
    too_many_dims.u64(0);
    too_many_dims.string("dims");
    too_many_dims.u32(5);
    CHECK_CODE(run_stream(std::move(too_many_dims.data), Config{}),
              ErrorCode::InvalidTensorDimensions);
}

void test_custom_resolver_and_trailing_data() {
    GgufBuilder builder;
    builder.begin(0, 1);
    TensorSpec custom;
    custom.name = "custom";
    custom.dims = {4};
    custom.ggml_type = 999;
    custom.payload = pattern_bytes(16, 77);
    builder.add_tensor(std::move(custom));
    const InputBytes model = builder.build();

    Config config;
    config.tensor_size_resolver = &custom_resolver;
    RunResult run = run_stream(model, config);
    CHECK(run.finish_status == Status::Complete);
    CHECK(run.error.code == ErrorCode::None);
    CHECK(run.recorder.layout.at(0).size_known);
    CHECK(run.recorder.layout.at(0).payload_bytes == 16);

    Recorder recorder;
    gguf_stream::Parser parser(config, recorder, &recorder);
    CHECK(parser.feed(model) == Status::Complete);
    CHECK(parser.finish() == Status::Complete);
    const std::byte trailing[1] = {std::byte{0}};
    CHECK(parser.feed(std::span<const std::byte>{trailing, 1}) == Status::Failed);
    CHECK(parser.error().code == ErrorCode::TrailingData);

    Config unknown_config;
    unknown_config.tensor_size_resolver = nullptr;  // Parser restores built-in resolver.
    GgufBuilder unknown_builder;
    unknown_builder.begin(0, 1);
    TensorSpec unknown;
    unknown.name = "unknown";
    unknown.dims = {4};
    unknown.ggml_type = 7777;
    unknown.payload = pattern_bytes(16, 78);
    unknown_builder.add_tensor(std::move(unknown));
    const InputBytes unknown_model = unknown_builder.build();
    RunResult unknown_run = run_stream(unknown_model, unknown_config);
    CHECK_CODE(unknown_run, ErrorCode::UnknownTensorType);
}

void test_parser_object_memory_budget() {
    static_assert(sizeof(gguf_stream::Parser) <= 64 * 1024,
                  "Parser state must fit in the 64 KiB working-memory budget");
    CHECK(sizeof(gguf_stream::Parser) <= 64u * 1024u);
}

void test_builtin_quant_geometry_and_framing() {
    uint64_t size = 0;
    const std::array<uint64_t, 1> q4k_dims{256};
    CHECK(gguf_stream::default_tensor_size(12, q4k_dims, size) && size == 144);

    const std::array<uint64_t, 1> q6k_dims{256};
    CHECK(gguf_stream::default_tensor_size(14, q6k_dims, size) && size == 210);

    const std::array<uint64_t, 1> iq2xxs_dims{256};
    CHECK(gguf_stream::default_tensor_size(16, iq2xxs_dims, size) && size == 66);

    const std::array<uint64_t, 1> iq4xs_dims{256};
    CHECK(gguf_stream::default_tensor_size(23, iq4xs_dims, size) && size == 136);

    const std::array<uint64_t, 1> iq4nl_dims{32};
    CHECK(gguf_stream::default_tensor_size(20, iq4nl_dims, size) && size == 18);

    GgufBuilder builder;
    builder.begin(0, 1);
    TensorSpec q4k;
    q4k.name = "blk.0.attn_q.weight";
    q4k.dims = {256};
    q4k.ggml_type = 12;
    q4k.payload = pattern_bytes(144, 5);
    builder.add_tensor(std::move(q4k));
    const InputBytes model = builder.build();

    RunResult run = run_stream(model, Config{});
    CHECK(run.finish_status == Status::Complete);
    CHECK(run.error.code == ErrorCode::None);
    CHECK(run.recorder.layout.at(0).size_known);
    CHECK(run.recorder.layout.at(0).payload_bytes == 144);
    CHECK(run.recorder.payload_end_hash.at(0) == fnv1a64(pattern_bytes(144, 5)));

    RunResult bytewise = run_stream(model, Config{}, {1});
    CHECK(bytewise.finish_status == Status::Complete);
    std::string difference;
    CHECK(same_event_stream(run.events, bytewise.events, &difference));
    if (!difference.empty()) std::cerr << "q4_k: " << difference << '\n';
}

}  // namespace

int main() {
    test_baseline_equivalence();
    test_canonical_blocks_and_large_strings();
    test_alignment_modes_and_padding_validation();
    test_depth_and_count_limits();
    test_format_errors_and_boundaries();
    test_custom_resolver_and_trailing_data();
    test_builtin_quant_geometry_and_framing();
    test_parser_object_memory_budget();

    if (failures == 0) {
        std::cout << "gguf parser conformance tests passed\n";
        return 0;
    }
    std::cerr << failures << " check(s) failed\n";
    return 1;
}
