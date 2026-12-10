#include "zstd_stream_decoder.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <random>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;

int g_failures = 0;

#define CHECK(condition)                                                       \
    do {                                                                       \
        if (!(condition)) {                                                    \
            std::fprintf(stderr, "CHECK failed at %s:%d: %s\n", __FILE__,      \
                         __LINE__, #condition);                                \
            ++g_failures;                                                      \
        }                                                                      \
    } while (false)

std::string hex(std::uint64_t value) {
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%llu",
                  static_cast<unsigned long long>(value));
    return buffer;
}

const char* block_type_name(zstd_stream::BlockType type) {
    switch (type) {
    case zstd_stream::BlockType::raw:
        return "raw";
    case zstd_stream::BlockType::rle:
        return "rle";
    case zstd_stream::BlockType::compressed:
        return "compressed";
    case zstd_stream::BlockType::reserved:
        return "reserved";
    }
    return "?";
}

const char* error_name(zstd_stream::ErrorCode code) {
    switch (code) {
    case zstd_stream::ErrorCode::none:
        return "none";
    case zstd_stream::ErrorCode::bad_magic:
        return "bad_magic";
    case zstd_stream::ErrorCode::truncated_input:
        return "truncated_input";
    case zstd_stream::ErrorCode::reserved_frame_header_bits:
        return "reserved_frame_header_bits";
    case zstd_stream::ErrorCode::invalid_frame_header:
        return "invalid_frame_header";
    case zstd_stream::ErrorCode::reserved_block_type:
        return "reserved_block_type";
    case zstd_stream::ErrorCode::block_too_large:
        return "block_too_large";
    case zstd_stream::ErrorCode::block_exceeds_window:
        return "block_exceeds_window";
    case zstd_stream::ErrorCode::decoded_size_overflow:
        return "decoded_size_overflow";
    case zstd_stream::ErrorCode::content_size_mismatch:
        return "content_size_mismatch";
    case zstd_stream::ErrorCode::malformed_compressed_block:
        return "malformed_compressed_block";
    }
    return "?";
}

struct Observation {
    std::vector<std::string> structural;
    std::map<std::pair<std::uint32_t, std::uint64_t>, Bytes> payload;
    std::uint64_t error_offset = 0;
    std::uint64_t decoded_size = 0;
    std::uint64_t frames = 0;
    bool failed = false;

    bool operator==(const Observation& other) const {
        return structural == other.structural && payload == other.payload &&
               error_offset == other.error_offset &&
               decoded_size == other.decoded_size && frames == other.frames &&
               failed == other.failed;
    }
};

void observe_event(Observation& observation,
                   const zstd_stream::Event& event) {
    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, zstd_stream::FrameHeaderInfo>) {
                observation.structural.push_back(
                    "FH frame=" + hex(value.frame_offset) +
                    " desc_off=" + hex(value.descriptor_offset) +
                    " end=" + hex(value.header_end) +
                    " hsize=" + hex(value.header_size) +
                    " desc=" + hex(value.descriptor) +
                    " single=" + (value.single_segment ? "1" : "0") +
                    " csum=" + (value.content_checksum ? "1" : "0") +
                    " has_size=" + (value.has_content_size ? "1" : "0") +
                    " size=" + hex(value.content_size) +
                    " window=" + hex(value.window_limit) +
                    " dict=" + hex(value.dictionary_id) +
                    " dict_len=" + hex(value.dictionary_id_size) +
                    " fcs_len=" + hex(value.content_size_field_size));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::SkippableFrameInfo>) {
                observation.structural.push_back(
                    "SF frame=" + hex(value.frame_offset) +
                    " end=" + hex(value.header_end) +
                    " payload=" + hex(value.payload_offset) +
                    " size=" + hex(value.payload_size) +
                    " magic=" + hex(value.magic));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::BlockHeaderInfo>) {
                observation.structural.push_back(
                    "BH frame=" + hex(value.frame_offset) +
                    " off=" + hex(value.header_offset) +
                    " payload_off=" + hex(value.payload_offset) +
                    " payload_size=" + hex(value.payload_size) +
                    " idx=" + hex(value.block_index) +
                    " size=" + hex(value.block_size) +
                    " type=" + block_type_name(value.type) +
                    " last=" + (value.last_block ? "1" : "0") +
                    " decoded_known=" +
                    (value.has_decoded_size ? "1" : "0") +
                    " decoded=" + hex(value.decoded_size));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::PayloadSlice>) {
                Bytes& target = observation.payload[{value.block_index,
                                                     value.payload_offset}];
                const std::size_t old_size = target.size();
                target.resize(old_size + value.data.size());
                std::copy(value.data.begin(), value.data.end(),
                          target.begin() + static_cast<std::ptrdiff_t>(old_size));
                CHECK(value.block_offset == old_size);
                CHECK(value.offset ==
                      value.payload_offset + value.block_offset);
                CHECK(value.block_offset + value.data.size() <=
                      value.payload_size);
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::ChecksumInfo>) {
                observation.structural.push_back(
                    "CK frame=" + hex(value.frame_offset) +
                    " off=" + hex(value.offset) + " size=" + hex(value.size));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::FrameEndInfo>) {
                observation.structural.push_back(
                    "FE frame=" + hex(value.frame_offset) +
                    " end=" + hex(value.end_offset) +
                    " decoded=" + hex(value.decoded_size) +
                    " decoded_known=" +
                    (value.decoded_size_known ? "1" : "0") +
                    " csum=" + (value.had_checksum ? "1" : "0"));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::ErrorInfo>) {
                observation.structural.push_back(
                    "ERR code=" + std::string(error_name(value.code)) +
                    " off=" + hex(value.offset));
                observation.error_offset = value.offset;
                observation.failed = true;
            }
        },
        event);
}

Observation run(std::span<const std::uint8_t> input,
                const std::vector<std::size_t>& chunks,
                zstd_stream::DecoderOptions options = {}) {
    Observation observation;
    zstd_stream::StreamDecoder decoder(
        [&](const zstd_stream::Event& event) {
            observe_event(observation, event);
        },
        std::move(options));

    std::size_t pos = 0;
    for (std::size_t chunk : chunks) {
        if (pos >= input.size()) {
            break;
        }
        const std::size_t take = std::min(chunk, input.size() - pos);
        const std::size_t consumed =
            decoder.feed(input.subspan(pos, take));
        CHECK(consumed <= take);
        pos += consumed;
        if (consumed != take) {
            break;
        }
    }
    if (pos < input.size() && decoder.ok()) {
        (void)decoder.feed(input.subspan(pos));
    }
    (void)decoder.finish();
    observation.error_offset = decoder.error().offset;
    observation.decoded_size = decoder.decoded_size();
    observation.frames = decoder.frames_completed();
    observation.failed = decoder.failed();
    return observation;
}

Observation run_whole(std::span<const std::uint8_t> input,
                      zstd_stream::DecoderOptions options = {}) {
    return run(input, {input.size()}, std::move(options));
}

Observation run_bytewise(std::span<const std::uint8_t> input,
                         zstd_stream::DecoderOptions options = {}) {
    std::vector<std::size_t> chunks;
    chunks.reserve(input.size());
    for (std::size_t i = 0; i < input.size(); ++i) {
        chunks.push_back(1);
    }
    return run(input, chunks, std::move(options));
}

std::vector<std::size_t> random_chunks(std::size_t total,
                                       std::uint32_t seed) {
    std::mt19937 rng(seed);
    std::vector<std::size_t> chunks;
    std::size_t left = total;
    while (left != 0) {
        const std::size_t take =
            1 + static_cast<std::size_t>(rng() % 17u);
        chunks.push_back(std::min(take, left));
        left -= chunks.back();
    }
    return chunks;
}

void check_invariance(std::span<const std::uint8_t> input,
                      zstd_stream::DecoderOptions options = {}) {
    const Observation whole = run_whole(input, options);
    const Observation bytewise = run_bytewise(input, options);
    CHECK(whole == bytewise);
    for (std::uint32_t seed = 1; seed <= 8; ++seed) {
        const Observation random =
            run(input, random_chunks(input.size(), seed), options);
        CHECK(whole == random);
    }
}

void append_le24(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
}

void append_block_header(Bytes& out, bool last, std::uint8_t type,
                         std::uint32_t size) {
    const std::uint32_t raw =
        (last ? 1u : 0u) | (std::uint32_t{type} << 1) | (size << 3);
    append_le24(out, raw);
}

void append_magic(Bytes& out) {
    out.push_back(0x28);
    out.push_back(0xB5);
    out.push_back(0x2F);
    out.push_back(0xFD);
}

Bytes make_raw_frame(std::uint32_t content_size, std::span<const std::uint8_t> payload,
                     bool checksum = false) {
    Bytes frame;
    append_magic(frame);
    // FCS flag 2 (four exact bytes), single segment.
    frame.push_back(static_cast<std::uint8_t>(0x80u | 0x20u |
                                              (checksum ? 0x04u : 0u)));
    frame.push_back(static_cast<std::uint8_t>(content_size));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 8));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 16));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 24));
    append_block_header(frame, true, 0, static_cast<std::uint32_t>(payload.size()));
    frame.insert(frame.end(), payload.begin(), payload.end());
    if (checksum) {
        frame.insert(frame.end(), {0x11, 0x22, 0x33, 0x44});
    }
    return frame;
}

Bytes make_rle_frame(std::uint32_t content_size, std::uint8_t value,
                     bool checksum = false) {
    Bytes frame;
    append_magic(frame);
    frame.push_back(static_cast<std::uint8_t>(0x80u | 0x20u |
                                              (checksum ? 0x04u : 0u)));
    frame.push_back(static_cast<std::uint8_t>(content_size));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 8));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 16));
    frame.push_back(static_cast<std::uint8_t>(content_size >> 24));
    append_block_header(frame, true, 1, content_size);
    frame.push_back(value);
    if (checksum) {
        frame.insert(frame.end(), {0xAA, 0xBB, 0xCC, 0xDD});
    }
    return frame;
}

Bytes make_multiblock_frame() {
    Bytes frame;
    append_magic(frame);
    // Non-single, no content size, no checksum. Window descriptor 0 -> 1 KiB.
    frame.push_back(0x00);
    frame.push_back(0x00);
    append_block_header(frame, false, 0, 3);
    frame.insert(frame.end(), {0x10, 0x20, 0x30});
    append_block_header(frame, false, 1, 300);
    frame.push_back(0x7F);
    append_block_header(frame, true, 0, 4);
    frame.insert(frame.end(), {0x40, 0x50, 0x60, 0x70});
    return frame;
}

const std::array<std::uint8_t, 9> kEmptyRealFrame = {
    0x28, 0xb5, 0x2f, 0xfd, 0x20, 0x00, 0x01, 0x00, 0x00,
};

const std::array<std::uint8_t, 130> kCompressedRealFrame = {
    0x28, 0xb5, 0x2f, 0xfd, 0x60, 0x68, 0x0f, 0xc5, 0x03, 0x00, 0x88, 0x68,
    0x65, 0x6c, 0x6c, 0x6f, 0x20, 0x77, 0x6f, 0x72, 0x6c, 0x64, 0x77, 0x6f,
    0x72, 0x6c, 0x64, 0x20, 0x81, 0x8d, 0xa8, 0xf1, 0x6b, 0x1c, 0xf1, 0x2b,
    0x63, 0x11, 0x18, 0x86, 0x83, 0x12, 0xf3, 0x01, 0x8b, 0xe3, 0x38, 0x8e,
    0x8f, 0xe3, 0x38, 0x8e, 0xe3, 0xe3, 0x38, 0x8e, 0xe3, 0xf4, 0x38, 0x8e,
    0xe3, 0x78, 0x3a, 0x8e, 0xe3, 0x38, 0x3e, 0x8e, 0xe3, 0x38, 0x8e, 0x8f,
    0xe3, 0x38, 0x8e, 0xd3, 0xe3, 0x38, 0x8e, 0xe3, 0xe9, 0x38, 0x8e, 0xe3,
    0xf8, 0x38, 0x8e, 0xe3, 0x38, 0x3e, 0x8e, 0xe3, 0x38, 0x4e, 0x8f, 0xe3,
    0x38, 0x8e, 0xa7, 0xe3, 0x38, 0x8e, 0xe3, 0xe3, 0x38, 0x8e, 0xe3, 0xf8,
    0x38, 0x8e, 0xe3, 0x38, 0x3d, 0x8e, 0xe3, 0x38, 0x9e, 0x8e, 0xe3, 0x38,
    0x8e, 0x0f, 0xe2, 0x13, 0x19, 0x58, 0x6a, 0x52, 0xb5, 0x0a,
};

const std::array<std::uint8_t, 210> kMultiBlockRealFrame = {
    0x28, 0xb5, 0x2f, 0xfd, 0xa0, 0x80, 0x84, 0x1e, 0x00, 0x94, 0x00, 0x00,
    0x50, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x01,
    0x00, 0xf3, 0xff, 0xcd, 0x0b, 0x12, 0x4c, 0x00, 0x00, 0x08, 0x63, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x65, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x67, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x69, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x61, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x63, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x65, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x67, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x69, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x61, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x63, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x65, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x67, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4c, 0x00, 0x00, 0x08, 0x69, 0x01,
    0x00, 0xfc, 0xff, 0x39, 0x10, 0x02, 0x4d, 0x00, 0x00, 0x08, 0x61, 0x01,
    0x00, 0x7c, 0x04, 0x1d, 0x08, 0x01,
};

void test_header_metadata_and_payload() {
    const Bytes raw = make_raw_frame(5, std::array<std::uint8_t, 5>{1, 2, 3, 4, 5},
                                     true);
    const Observation whole = run_whole(raw);
    CHECK(!whole.failed);
    CHECK(whole.frames == 1);
    CHECK(whole.payload.size() == 1);
    CHECK(whole.payload.begin()->second ==
          (Bytes{1, 2, 3, 4, 5}));
    CHECK(whole.structural.size() == 4); // header, block, checksum, end
    CHECK(whole.structural[0].find("size=5") != std::string::npos);
    CHECK(whole.structural[0].find("window=5") != std::string::npos);
    CHECK(whole.structural[0].find("csum=1") != std::string::npos);
    check_invariance(raw);

    const Bytes rle = make_rle_frame(300, 0x5A, true);
    const Observation rle_observation = run_whole(rle);
    CHECK(!rle_observation.failed);
    CHECK(rle_observation.decoded_size == 300);
    CHECK(rle_observation.payload.at({0, 12}) == Bytes{0x5A});
    CHECK(rle_observation.structural[1].find("decoded=300") !=
          std::string::npos);
    check_invariance(rle);

    const Bytes multi = make_multiblock_frame();
    const Observation multi_observation = run_whole(multi);
    CHECK(!multi_observation.failed);
    CHECK(multi_observation.decoded_size == 307);
    CHECK(multi_observation.frames == 1);
    CHECK(multi_observation.payload.size() == 3);
    check_invariance(multi);
}

void test_dictionary_sizes_and_fcs_forms() {
    // Every dictionary-ID width and every content-size width, split at every
    // byte boundary by check_invariance.
    for (std::uint8_t dict_flag = 0; dict_flag <= 3; ++dict_flag) {
        for (std::uint8_t fcs_flag = 0; fcs_flag <= 3; ++fcs_flag) {
            if (fcs_flag == 0 && dict_flag != 0) {
                // For a non-single frame, FCS flag 0 means no FCS field.
            }
            Bytes frame;
            append_magic(frame);
            const std::uint8_t descriptor =
                static_cast<std::uint8_t>((fcs_flag << 6) | (dict_flag));
            frame.push_back(descriptor);
            frame.push_back(0x00); // window 1 KiB
            const std::array<std::uint8_t, 4> dict_sizes = {0, 1, 2, 4};
            const std::uint8_t dict_size = dict_sizes[dict_flag];
            const std::uint32_t dict_value = 0x01020304u;
            for (std::uint8_t i = 0; i < dict_size; ++i) {
                frame.push_back(static_cast<std::uint8_t>(dict_value >> (8 * i)));
            }
            const std::array<std::uint8_t, 4> fcs_sizes = {0, 2, 4, 8};
            const std::uint8_t fcs_size = fcs_sizes[fcs_flag];
            const std::uint64_t encoded_content =
                (fcs_flag == 1) ? 0 : 4096;
            const std::uint64_t decoded_content =
                (fcs_flag == 0) ? 0 : (fcs_flag == 1 ? 256 : 4096);
            for (std::uint8_t i = 0; i < fcs_size; ++i) {
                frame.push_back(
                    static_cast<std::uint8_t>(encoded_content >> (8 * i)));
            }
            append_block_header(frame, true, 1,
                                static_cast<std::uint32_t>(decoded_content));
            frame.push_back(0x00);
            const Observation observation = run_whole(frame);
            CHECK(!observation.failed);
            CHECK(observation.structural[0].find(
                      "dict_len=" + hex(dict_size)) != std::string::npos);
            CHECK(observation.structural[0].find(
                      "fcs_len=" + hex(fcs_size)) != std::string::npos);
            check_invariance(frame);
        }
    }
}

void test_skippable_frames() {
    Bytes frame;
    frame.insert(frame.end(), {0x50, 0x2A, 0x4D, 0x18});
    frame.insert(frame.end(), {0x03, 0x00, 0x00, 0x00});
    frame.insert(frame.end(), {0xDE, 0xAD, 0xBE});
    const Bytes raw = make_raw_frame(1, std::array<std::uint8_t, 1>{0x7E});
    frame.insert(frame.end(), raw.begin(), raw.end());
    frame.insert(frame.end(), {0x5F, 0x2A, 0x4D, 0x18, 0x00, 0x00, 0x00, 0x00});

    const Observation observation = run_whole(frame);
    CHECK(!observation.failed);
    CHECK(observation.frames == 3);
    CHECK(observation.payload.size() == 1); // skippable payload is filtered
    CHECK(observation.structural.size() ==
          2 + 1 + 1 + 1 + 2); // skip hdr/end, raw hdr/payload?, checksum? no
    check_invariance(frame);
}

void test_reserved_bits() {
    for (std::uint8_t bit : {std::uint8_t{0x08}, std::uint8_t{0x10},
                             std::uint8_t{0x18}}) {
        Bytes frame;
        append_magic(frame);
        frame.push_back(bit);
        const Observation whole = run_whole(frame);
        CHECK(whole.failed);
        CHECK(whole.error_offset == 4);
        CHECK(whole.structural.back().find("reserved_frame_header_bits") !=
              std::string::npos);
        check_invariance(frame);
    }
}

void test_bad_magic() {
    struct Case {
        Bytes bytes;
        std::uint64_t offset;
    };
    const std::vector<Case> cases = {
        {{0x00}, 0},
        {{0x28, 0x00}, 1},
        {{0x28, 0xB5, 0x00}, 2},
        {{0x28, 0xB5, 0x2F, 0x00}, 3},
        {{0x50, 0x00}, 1},
        {{0x50, 0x2A, 0x4D, 0x19}, 3},
        {{0x50, 0x2A, 0x4D, 0x20}, 3},
    };
    for (const Case& test : cases) {
        const Observation whole = run_whole(test.bytes);
        CHECK(whole.failed);
        CHECK(whole.error_offset == test.offset);
        check_invariance(test.bytes);
    }
}

void test_reserved_block_type() {
    Bytes frame;
    append_magic(frame);
    frame.push_back(0x00);
    frame.push_back(0x00);
    append_block_header(frame, false, 3, 1);
    const Observation observation = run_whole(frame);
    CHECK(observation.failed);
    CHECK(observation.error_offset == 6);
    CHECK(observation.structural.back().find("reserved_block_type") !=
          std::string::npos);
    check_invariance(frame);
}

void test_block_size_limit() {
    for (std::uint32_t size :
         {static_cast<std::uint32_t>(zstd_stream::kMaximumBlockSize + 1),
          0x1FFFFFu}) {
        Bytes frame;
        append_magic(frame);
        frame.push_back(0x00);
        frame.push_back(0x00);
        append_block_header(frame, false, 0, size);
        const Observation observation = run_whole(frame);
        CHECK(observation.failed);
        CHECK(observation.error_offset == 8);
        CHECK(observation.structural.back().find("block_too_large") !=
              std::string::npos);
        check_invariance(frame);
    }
}

void test_content_size_mismatch() {
    // Short: declared 5, actual 4. The error is exposed at the first byte
    // after the last payload (checksum/frame boundary).
    Bytes short_frame = make_raw_frame(5, std::array<std::uint8_t, 4>{1, 2, 3, 4});
    Observation observation = run_whole(short_frame);
    CHECK(observation.failed);
    CHECK(observation.error_offset == short_frame.size());
    CHECK(observation.structural.back().find("content_size_mismatch") !=
          std::string::npos);
    check_invariance(short_frame);

    // Over: declared 3, actual raw block 4. The raw block size is known at the
    // third block-header byte, so the parser fails there.
    Bytes over_frame = make_raw_frame(3, std::array<std::uint8_t, 4>{1, 2, 3, 4});
    observation = run_whole(over_frame);
    CHECK(observation.failed);
    CHECK(observation.error_offset == 11);
    CHECK(observation.structural.back().find("content_size_mismatch") !=
          std::string::npos);
    check_invariance(over_frame);

    // RLE blocks account their expanded size, not their one-byte payload.
    Bytes rle_short = make_rle_frame(300, 0x00);
    rle_short[5] = 0x2D; // declared content size 301, RLE expands to 300
    rle_short[6] = 0x01;
    rle_short[7] = 0x00;
    rle_short[8] = 0x00;
    observation = run_whole(rle_short);
    CHECK(observation.failed);
    CHECK(observation.error_offset == rle_short.size());
    check_invariance(rle_short);

    // Two blocks where the total also happens to equal a wrong value.
    Bytes multi;
    append_magic(multi);
    multi.push_back(0xA0); // 4-byte exact FCS, single segment
    multi.insert(multi.end(), {0x04, 0x00, 0x00, 0x00});
    append_block_header(multi, false, 0, 2);
    multi.insert(multi.end(), {1, 2});
    append_block_header(multi, true, 0, 1);
    multi.push_back(3);
    observation = run_whole(multi);
    CHECK(observation.failed);
    CHECK(observation.error_offset == multi.size());
    check_invariance(multi);
}

void test_truncation_offsets() {
    const Bytes raw = make_raw_frame(5, std::array<std::uint8_t, 5>{1, 2, 3, 4, 5},
                                     true);
    for (std::size_t cut = 1; cut < raw.size(); ++cut) {
        Bytes partial(raw.begin(), raw.begin() + static_cast<std::ptrdiff_t>(cut));
        const Observation observation = run_whole(partial);
        CHECK(observation.failed);
        CHECK(observation.error_offset == cut);
        CHECK(observation.structural.back().find("truncated_input") !=
              std::string::npos);
        check_invariance(partial);
    }
}

void test_empty_and_complete() {
    Observation observation = run_whole(std::span<const std::uint8_t>{});
    CHECK(!observation.failed);
    CHECK(observation.frames == 0);

    zstd_stream::StreamDecoder decoder;
    CHECK(decoder.finish());
    CHECK(decoder.ok());

    // A one-byte single-segment FCS is direct, not biased by 256.
    Bytes empty_frame;
    append_magic(empty_frame);
    empty_frame.push_back(0x20);
    empty_frame.push_back(0x00);
    append_block_header(empty_frame, true, 0, 0);
    observation = run_whole(empty_frame);
    CHECK(!observation.failed);
    CHECK(observation.frames == 1);
    CHECK(observation.structural[0].find("size=0") != std::string::npos);
    CHECK(observation.structural[0].find("window=0") != std::string::npos);
    check_invariance(empty_frame);

    Bytes small_frame;
    append_magic(small_frame);
    small_frame.push_back(0x20);
    small_frame.push_back(static_cast<std::uint8_t>(200));
    append_block_header(small_frame, true, 0, 200);
    for (std::uint8_t i = 0; i < 200; ++i) {
        small_frame.push_back(i);
    }
    observation = run_whole(small_frame);
    CHECK(!observation.failed);
    CHECK(observation.decoded_size == 200);
    check_invariance(small_frame);
}

void test_real_zstd_frames() {
    const Observation empty = run_whole(kEmptyRealFrame);
    CHECK(!empty.failed);
    CHECK(empty.frames == 1);
    CHECK(empty.decoded_size == 0);
    check_invariance(kEmptyRealFrame);

    const Observation compressed = run_whole(kCompressedRealFrame);
    CHECK(!compressed.failed);
    CHECK(compressed.frames == 1);
    CHECK(compressed.structural[0].find("size=4200") != std::string::npos);
    CHECK(compressed.structural[1].find("type=compressed") !=
          std::string::npos);
    CHECK(compressed.payload.size() == 1);
    check_invariance(kCompressedRealFrame);

    const Observation multi = run_whole(kMultiBlockRealFrame);
    CHECK(!multi.failed);
    CHECK(multi.frames == 1);
    CHECK(multi.payload.size() == 16);
    CHECK(multi.decoded_size == 2000000);
    check_invariance(kMultiBlockRealFrame);

    // The built-in size-only sequence analyzer makes compressed blocks
    // participate in declared-content-size validation.
    std::vector<std::uint8_t> bad_fcs(kCompressedRealFrame.begin(),
                                      kCompressedRealFrame.end());
    bad_fcs[5] = 0x67; // 4199 declared, 4200 actually decoded
    bad_fcs[6] = 0x0f;
    const Observation too_small = run_whole(bad_fcs);
    CHECK(too_small.failed);
    CHECK(too_small.structural.back().find("content_size_mismatch") !=
          std::string::npos);
    check_invariance(bad_fcs);

    bad_fcs[5] = 0x69; // 4201 declared, 4200 actually decoded
    const Observation too_large = run_whole(bad_fcs);
    CHECK(too_large.failed);
    CHECK(too_large.structural.back().find("content_size_mismatch") !=
          std::string::npos);
    check_invariance(bad_fcs);
}

void test_random_mutations_are_split_invariant() {
    const Bytes base = make_multiblock_frame();
    std::mt19937 rng(0xC0FFEEu);
    for (std::uint32_t iteration = 0; iteration < 300; ++iteration) {
        Bytes mutated = base;
        const std::size_t edits = 1 + static_cast<std::size_t>(rng() % 4u);
        for (std::size_t i = 0; i < edits; ++i) {
            const std::size_t index =
                static_cast<std::size_t>(rng() % mutated.size());
            mutated[index] ^= static_cast<std::uint8_t>(1u << (rng() % 8u));
        }
        check_invariance(mutated);
    }
}

void test_memory_safety_random_streams() {
    // This test is intended to be run under ASan/UBSan as well as normally.
    // The decoder must never index outside the supplied span or retain input.
    std::mt19937 rng(0x5EEDu);
    for (std::uint32_t iteration = 0; iteration < 1000; ++iteration) {
        const std::size_t length = static_cast<std::size_t>(rng() % 600u);
        Bytes bytes(length);
        for (auto& byte : bytes) {
            byte = static_cast<std::uint8_t>(rng() & 0xFFu);
        }
        if (length >= 4 && (iteration & 1u) != 0) {
            bytes[0] = 0x28;
            bytes[1] = 0xB5;
            bytes[2] = 0x2F;
            bytes[3] = 0xFD;
        }
        const auto chunks = random_chunks(bytes.size(), iteration + 1);
        zstd_stream::StreamDecoder decoder(
            [](const zstd_stream::Event&) {});
        std::size_t pos = 0;
        for (std::size_t chunk : chunks) {
            if (pos >= bytes.size()) {
                break;
            }
            const std::size_t take = std::min(chunk, bytes.size() - pos);
            const std::size_t consumed = decoder.feed(
                std::span<const std::uint8_t>(bytes).subspan(pos, take));
            CHECK(consumed <= take);
            pos += consumed;
            if (consumed != take) {
                break;
            }
        }
        if (decoder.ok() && pos < bytes.size()) {
            (void)decoder.feed(
                std::span<const std::uint8_t>(bytes).subspan(pos));
        }
        (void)decoder.finish();
        CHECK(decoder.offset() <= bytes.size());
    }
}

void test_oracle_contract() {
    // A compressed block with a declared content size and a supplied oracle.
    Bytes frame;
    append_magic(frame);
    frame.push_back(0xA0);
    frame.insert(frame.end(), {0x07, 0x00, 0x00, 0x00});
    append_block_header(frame, true, 2, 3);
    frame.insert(frame.end(), {0x00, 0x00, 0x00});

    zstd_stream::DecoderOptions options;
    options.decompressed_size_policy = zstd_stream::DecompressedSizePolicy::strict;
    options.compressed_size_oracle =
        [](std::span<const std::uint8_t> payload)
        -> std::optional<std::uint64_t> {
        CHECK(payload.size() == 3);
        return std::optional<std::uint64_t>(7);
    };
    Observation observation = run_whole(frame, options);
    CHECK(!observation.failed);
    CHECK(observation.decoded_size == 7);
    check_invariance(frame, options);

    options.compressed_size_oracle =
        [](std::span<const std::uint8_t>) -> std::optional<std::uint64_t> {
        return std::optional<std::uint64_t>(6);
    };
    observation = run_whole(frame, options);
    CHECK(observation.failed);
    CHECK(observation.error_offset == frame.size());
    check_invariance(frame, options);

    options.compressed_size_oracle =
        [](std::span<const std::uint8_t>) -> std::optional<std::uint64_t> {
        return std::nullopt;
    };
    observation = run_whole(frame, options);
    CHECK(observation.failed);
    CHECK(observation.structural.back().find("malformed_compressed_block") !=
          std::string::npos);
    check_invariance(frame, options);
}

} // namespace

int main() {
    test_header_metadata_and_payload();
    test_dictionary_sizes_and_fcs_forms();
    test_skippable_frames();
    test_reserved_bits();
    test_bad_magic();
    test_reserved_block_type();
    test_block_size_limit();
    test_content_size_mismatch();
    test_truncation_offsets();
    test_empty_and_complete();
    test_real_zstd_frames();
    test_random_mutations_are_split_invariant();
    test_memory_safety_random_streams();
    test_oracle_contract();

    if (g_failures != 0) {
        std::fprintf(stderr, "%d test assertion(s) failed\n", g_failures);
        return EXIT_FAILURE;
    }
    std::printf("all zstd stream decoder tests passed\n");
    return EXIT_SUCCESS;
}
