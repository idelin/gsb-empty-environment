#include "flac_audit/flac_audit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const char* expression, const char* file,
           int line) {
    if (!condition) {
        std::fprintf(stderr, "%s:%d: check failed: %s\n", file, line,
                     expression);
        ++failures;
    }
}

#define CHECK(expression) check((expression), #expression, __FILE__, __LINE__)

void expect_status(const flac_audit::AuditReport& report,
                   flac_audit::Status expected) {
    if (report.status != expected) {
        std::fprintf(stderr,
                     "expected status %s (%u), got %s (%u): %s at %zu\n",
                     flac_audit::status_message(expected),
                     static_cast<unsigned>(expected),
                     flac_audit::status_message(report.status),
                     static_cast<unsigned>(report.status),
                     report.error_message.c_str(), report.error_offset);
        ++failures;
    }
}

void append_u16_be(std::vector<std::uint8_t>& output, std::uint16_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 8U));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u24_be(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 16U));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u32_be(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value >> 24U));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
}

void append_u32_le(std::vector<std::uint8_t>& output, std::uint32_t value) {
    output.push_back(static_cast<std::uint8_t>(value & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 8U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>((value >> 16U) & 0xFFU));
    output.push_back(static_cast<std::uint8_t>(value >> 24U));
}

void append_u64_be(std::vector<std::uint8_t>& output, std::uint64_t value) {
    for (unsigned shift = 56U;; shift -= 8U) {
        output.push_back(static_cast<std::uint8_t>(value >> shift));
        if (shift == 0U) {
            break;
        }
    }
}

void append_string(std::vector<std::uint8_t>& output,
                   const std::string& text) {
    output.insert(output.end(), text.begin(), text.end());
}

std::vector<std::uint8_t> make_stream_info(
    std::uint16_t min_block_size, std::uint16_t max_block_size,
    std::uint32_t min_frame_size, std::uint32_t max_frame_size,
    std::uint32_t sample_rate, std::uint8_t channels,
    std::uint8_t bits_per_sample, std::uint64_t total_samples) {
    std::vector<std::uint8_t> payload;
    append_u16_be(payload, min_block_size);
    append_u16_be(payload, max_block_size);
    append_u24_be(payload, min_frame_size);
    append_u24_be(payload, max_frame_size);

    std::uint64_t packed =
        (static_cast<std::uint64_t>(sample_rate) << 44U) |
        ((static_cast<std::uint64_t>(channels) - 1U) << 41U) |
        ((static_cast<std::uint64_t>(bits_per_sample) - 1U) << 36U) |
        (total_samples & 0xFFFFFFFFFULL);
    append_u64_be(payload, packed);
    payload.resize(34U, 0U);
    return payload;
}

struct SeekEntry {
    std::uint64_t sample = 0;
    std::uint64_t offset = 0;
    std::uint32_t samples = 0;
};

std::vector<std::uint8_t> make_seek_table(
    const std::vector<SeekEntry>& entries) {
    std::vector<std::uint8_t> payload;
    for (const SeekEntry& entry : entries) {
        append_u64_be(payload, entry.sample);
        append_u64_be(payload, entry.offset);
        append_u16_be(payload, static_cast<std::uint16_t>(entry.samples));
    }
    return payload;
}

std::vector<std::uint8_t> make_vorbis_comment(
    const std::string& vendor, const std::vector<std::string>& comments) {
    std::vector<std::uint8_t> payload;
    append_u32_le(payload, static_cast<std::uint32_t>(vendor.size()));
    append_string(payload, vendor);
    append_u32_le(payload, static_cast<std::uint32_t>(comments.size()));
    for (const std::string& comment : comments) {
        append_u32_le(payload, static_cast<std::uint32_t>(comment.size()));
        append_string(payload, comment);
    }
    return payload;
}

std::vector<std::uint8_t> make_picture(
    const std::string& mime, const std::string& description,
    std::uint32_t width, std::uint32_t height,
    const std::vector<std::uint8_t>& image) {
    std::vector<std::uint8_t> payload;
    append_u32_be(payload, 3U);
    append_u32_be(payload, static_cast<std::uint32_t>(mime.size()));
    append_string(payload, mime);
    append_u32_be(payload, static_cast<std::uint32_t>(description.size()));
    append_string(payload, description);
    append_u32_be(payload, width);
    append_u32_be(payload, height);
    append_u32_be(payload, 24U);
    append_u32_be(payload, 0U);
    append_u32_be(payload, static_cast<std::uint32_t>(image.size()));
    payload.insert(payload.end(), image.begin(), image.end());
    return payload;
}

struct Block {
    std::uint8_t type = 0;
    bool last = false;
    std::vector<std::uint8_t> payload;
};

std::vector<std::uint8_t> build_stream(
    const std::vector<Block>& blocks,
    const std::vector<std::uint8_t>& audio = {}) {
    std::vector<std::uint8_t> output;
    output.insert(output.end(), {'f', 'L', 'a', 'C'});
    for (const Block& block : blocks) {
        std::uint8_t first =
            static_cast<std::uint8_t>(block.type & 0x7FU);
        if (block.last) {
            first = static_cast<std::uint8_t>(first | 0x80U);
        }
        output.push_back(first);
        const std::uint32_t length =
            static_cast<std::uint32_t>(block.payload.size());
        append_u24_be(output, length);
        output.insert(output.end(), block.payload.begin(),
                      block.payload.end());
    }
    output.insert(output.end(), audio.begin(), audio.end());
    return output;
}

void append_utf8_number(std::vector<std::uint8_t>& output,
                        std::uint64_t value) {
    if (value < 0x80U) {
        output.push_back(static_cast<std::uint8_t>(value));
        return;
    }

    unsigned count = 0;
    if (value < 0x800ULL) {
        count = 2U;
    } else if (value < 0x10000ULL) {
        count = 3U;
    } else if (value < 0x200000ULL) {
        count = 4U;
    } else if (value < 0x4000000ULL) {
        count = 5U;
    } else if (value < 0x80000000ULL) {
        count = 6U;
    } else {
        count = 7U;
    }

    std::uint8_t lead = 0U;
    if (count == 2U) {
        lead = 0xC0U;
    } else if (count == 3U) {
        lead = 0xE0U;
    } else if (count == 4U) {
        lead = 0xF0U;
    } else if (count == 5U) {
        lead = 0xF8U;
    } else if (count == 6U) {
        lead = 0xFCU;
    } else {
        lead = 0xFEU;
    }
    if (count == 7U) {
        output.push_back(lead);
    } else {
        const std::uint64_t payload =
            value >> (6U * static_cast<unsigned>(count - 1U));
        const std::uint8_t tail_mask =
            static_cast<std::uint8_t>((1U << (8U - count)) - 1U);
        output.push_back(static_cast<std::uint8_t>(
            lead | (static_cast<std::uint8_t>(payload) & tail_mask)));
    }

    for (unsigned index = 1U; index < count; ++index) {
        const unsigned shift = 6U * (count - 1U - index);
        output.push_back(static_cast<std::uint8_t>(
            0x80U | ((value >> shift) & 0x3FU)));
    }
}

std::vector<std::uint8_t> make_constant_frame(
    std::uint64_t number, bool variable, std::uint16_t sample,
    std::uint8_t channels = 1U) {
    std::vector<std::uint8_t> frame;
    frame.push_back(0xFFU);
    frame.push_back(variable ? 0xF9U : 0xF8U);
    frame.push_back(static_cast<std::uint8_t>((1U << 4U) | 9U));
    frame.push_back(static_cast<std::uint8_t>(
        (static_cast<unsigned>(channels - 1U) << 4U) | (4U << 1U)));
    append_utf8_number(frame, number);
    frame.push_back(flac_audit::crc8(frame.data(), frame.size()));
    for (std::uint8_t channel = 0; channel < channels; ++channel) {
        frame.push_back(0x00U);
        frame.push_back(static_cast<std::uint8_t>(sample >> 8U));
        frame.push_back(static_cast<std::uint8_t>(sample & 0xFFU));
    }
    const std::uint16_t footer =
        flac_audit::crc16(frame.data(), frame.size());
    frame.push_back(static_cast<std::uint8_t>(footer >> 8U));
    frame.push_back(static_cast<std::uint8_t>(footer & 0xFFU));
    return frame;
}

struct ValidStream {
    std::vector<std::uint8_t> bytes;
    std::size_t audio_offset = 0;
    std::size_t first_frame_size = 0;
    std::size_t second_frame_size = 0;
};

class BitWriter {
public:
    void put(std::uint32_t value, unsigned count) {
        for (unsigned index = count; index > 0U; --index) {
            if (bit_offset_ == 0U) {
                bytes_.push_back(0U);
            }
            const unsigned source_bit = index - 1U;
            if (((value >> source_bit) & 1U) != 0U) {
                const unsigned target_bit = 7U - bit_offset_;
                bytes_.back() = static_cast<std::uint8_t>(
                    bytes_.back() |
                    static_cast<std::uint8_t>(1U << target_bit));
            }
            bit_offset_ = (bit_offset_ + 1U) % 8U;
        }
    }

    const std::vector<std::uint8_t>& bytes() const { return bytes_; }

private:
    std::vector<std::uint8_t> bytes_;
    unsigned bit_offset_ = 0U;
};

std::vector<std::uint8_t> make_short_frame(
    const std::vector<std::uint8_t>& subframe, std::uint16_t block_size,
    std::uint8_t bps_code = 4U, std::uint64_t number = 0U) {
    std::vector<std::uint8_t> frame;
    frame.push_back(0xFFU);
    frame.push_back(0xF8U);
    frame.push_back(static_cast<std::uint8_t>((6U << 4U) | 9U));
    frame.push_back(
        static_cast<std::uint8_t>((bps_code & 0x07U) << 1U));
    append_utf8_number(frame, number);
    frame.push_back(static_cast<std::uint8_t>(block_size - 1U));
    frame.push_back(flac_audit::crc8(frame.data(), frame.size()));
    frame.insert(frame.end(), subframe.begin(), subframe.end());
    const std::uint16_t footer =
        flac_audit::crc16(frame.data(), frame.size());
    frame.push_back(static_cast<std::uint8_t>(footer >> 8U));
    frame.push_back(static_cast<std::uint8_t>(footer & 0xFFU));
    return frame;
}

std::vector<std::uint8_t> make_verbatim_subframe(std::uint16_t sample) {
    BitWriter writer;
    writer.put(0U, 1U);
    writer.put(1U, 6U);
    writer.put(0U, 1U);
    for (unsigned index = 0; index < 16U; ++index) {
        writer.put(static_cast<std::uint32_t>(sample + index), 16U);
    }
    return writer.bytes();
}

std::vector<std::uint8_t> make_fixed_subframe() {
    BitWriter writer;
    writer.put(0U, 1U);
    writer.put(8U, 6U);
    writer.put(0U, 1U);
    writer.put(0U, 2U);
    writer.put(0U, 4U);
    writer.put(0U, 4U);
    for (unsigned index = 0; index < 16U; ++index) {
        writer.put(1U, 1U);
    }
    return writer.bytes();
}

std::vector<std::uint8_t> make_lpc_subframe() {
    BitWriter writer;
    writer.put(0U, 1U);
    writer.put(32U, 6U);
    writer.put(0U, 1U);
    writer.put(0x1234U, 16U);
    writer.put(3U, 4U);
    writer.put(0U, 5U);
    writer.put(0U, 4U);
    writer.put(0U, 2U);
    writer.put(0U, 4U);
    writer.put(0U, 4U);
    for (unsigned index = 0; index < 15U; ++index) {
        writer.put(1U, 1U);
    }
    return writer.bytes();
}

std::vector<std::uint8_t> make_constant_subframe(std::uint16_t sample) {
    BitWriter writer;
    writer.put(0U, 1U);
    writer.put(0U, 6U);
    writer.put(0U, 1U);
    writer.put(sample, 16U);
    return writer.bytes();
}

ValidStream make_valid_stream(bool variable = false) {
    const std::vector<std::uint8_t> first =
        make_constant_frame(variable ? 0U : 0U, variable, 1U);
    const std::vector<std::uint8_t> second =
        make_constant_frame(variable ? 192U : 1U, variable, 2U);

    std::vector<std::uint8_t> audio = first;
    audio.insert(audio.end(), second.begin(), second.end());

    std::vector<Block> blocks;
    blocks.push_back(
        {0U, false,
         make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 384U)});
    blocks.push_back({2U, false, {'T', 'E', 'S', 'T', 1U, 2U}});
    blocks.push_back(
        {3U, false, make_seek_table({{0U, 0U, 192U},
                                     {192U, first.size(), 192U}})});
    blocks.push_back(
        {4U, false, make_vorbis_comment("reference", {"TITLE=audit"})});
    blocks.push_back({1U, false, std::vector<std::uint8_t>(5U, 0U)});
    blocks.push_back(
        {6U, true,
         make_picture("image/png", "cover", 1U, 1U, {1U, 2U, 3U, 4U})});

    ValidStream result;
    result.bytes = build_stream(blocks, audio);
    result.audio_offset = result.bytes.size() - audio.size();
    result.first_frame_size = first.size();
    result.second_frame_size = second.size();
    return result;
}

std::vector<std::uint8_t> metadata_only_stream(
    const std::vector<Block>& tail_blocks, std::uint64_t total_samples = 0U) {
    std::vector<Block> blocks;
    blocks.push_back({0U, tail_blocks.empty(),
                      make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U,
                                       total_samples)});
    blocks.insert(blocks.end(), tail_blocks.begin(), tail_blocks.end());
    return build_stream(blocks);
}

void test_crc_vectors() {
    const char* text = "123456789";
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(text);
    CHECK(flac_audit::crc8(bytes, 9U) == 0xF4U);
    CHECK(flac_audit::crc16(bytes, 9U) == 0xFEE8U);
}

void test_valid_fixed_and_variable_streams() {
    for (bool variable : {false, true}) {
        const ValidStream built = make_valid_stream(variable);
        const flac_audit::AuditReport report =
            flac_audit::audit_flac(built.bytes);
        CHECK(report.ok());
        expect_status(report, flac_audit::Status::Ok);
        CHECK(report.metadata_blocks.size() == 6U);
        CHECK(report.seek_points.size() == 2U);
        CHECK(report.frames.size() == 2U);
        CHECK(report.stream_info.sample_rate == 44100U);
        CHECK(report.stream_info.channels == 1U);
        CHECK(report.stream_info.total_samples == 384U);
        CHECK(report.audio_offset == built.audio_offset);
        CHECK(report.audio_bytes ==
              static_cast<std::uint64_t>(built.bytes.size() -
                                         built.audio_offset));
        if (report.frames.size() == 2U) {
            CHECK(report.frames[0].size == built.first_frame_size);
            CHECK(report.frames[1].size == built.second_frame_size);
            CHECK(report.frames[0].first_sample == 0U);
            CHECK(report.frames[1].first_sample == 192U);
            CHECK(report.frames[1].variable_blocking == variable);
        }
        CHECK(flac_audit::validate_flac(built.bytes));
    }
}

void test_compound_subframes() {
    const std::vector<std::vector<std::uint8_t>> subframes = {
        make_verbatim_subframe(10U), make_fixed_subframe(),
        make_lpc_subframe()};
    for (const std::vector<std::uint8_t>& subframe : subframes) {
        const std::vector<std::uint8_t> audio =
            make_short_frame(subframe, 16U);
        const std::vector<Block> blocks = {
            {0U, true,
             make_stream_info(16U, 16U, 0U, 0U, 44100U, 1U, 16U, 16U)}};
        const auto report = flac_audit::audit_flac(build_stream(blocks, audio));
        CHECK(report.ok());
        if (!report.ok()) {
            std::fprintf(stderr, "compound subframe failed: %s at %zu: %s\n",
                         flac_audit::status_message(report.status),
                         report.error_offset, report.error_message.c_str());
        }
        if (report.frames.size() == 1U) {
            CHECK(report.frames[0].block_size == 16U);
            CHECK(report.frames[0].size == audio.size());
        }
    }
}

void test_smaller_final_frame() {
    std::vector<std::uint8_t> audio = make_constant_frame(0U, false, 1U);
    const std::vector<std::uint8_t> final_frame =
        make_short_frame(make_constant_subframe(2U), 16U, 4U, 1U);
    audio.insert(audio.end(), final_frame.begin(), final_frame.end());

    const std::vector<Block> blocks = {
        {0U, true,
         make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 208U)}};
    const auto report = flac_audit::audit_flac(build_stream(blocks, audio));
    CHECK(report.ok());
    if (!report.ok()) {
        std::fprintf(stderr, "small final frame failed: %s at %zu: %s\n",
                     flac_audit::status_message(report.status),
                     report.error_offset, report.error_message.c_str());
    }
    CHECK(report.frames.size() == 2U);
    if (report.frames.size() == 2U) {
        CHECK(report.frames[0].block_size == 192U);
        CHECK(report.frames[1].block_size == 16U);
    }
}

void test_duplicate_and_reserved_metadata() {
    {
        std::vector<Block> blocks;
        const auto stream =
            make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U);
        blocks.push_back({0U, false, stream});
        blocks.push_back({0U, true, stream});
        const auto bytes = build_stream(blocks);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::DuplicateStreamInfo);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        blocks.push_back({127U, true, {}});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidMetadataBlockType);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        blocks.push_back({7U, true, {}});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::ReservedMetadataBlockType);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        blocks.push_back(
            {3U, false, make_seek_table({{0U, 0U, 192U}})});
        blocks.push_back(
            {3U, true, make_seek_table({{192U, 1U, 192U}})});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::DuplicateSeekTable);
    }
}

void test_streaminfo_limits() {
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, true,
             make_stream_info(15U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidStreamInfo);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, true,
             make_stream_info(192U, 4096U, 10U, 5U, 44100U, 1U, 16U, 0U)});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidStreamInfo);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, true,
             make_stream_info(192U, 192U, 0U, 0U, 700000U, 1U, 16U, 0U)});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidStreamInfo);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, true,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 1U, 0U)});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidStreamInfo);
    }
}

void test_seek_table_failures() {
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 192U)});
        blocks.push_back(
            {3U, false,
             make_seek_table(
                 {{0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFFFFFFULL, 0xFFFFU},
                  {0U, 0U, 192U}})});
        blocks.push_back({1U, true, {}});
        const auto frame = make_constant_frame(0U, false, 1U);
        const auto report =
            flac_audit::audit_flac(build_stream(blocks, frame));
        CHECK(report.ok());
        CHECK(report.seek_points.size() == 2U);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 384U)});
        blocks.push_back(
            {3U, false, make_seek_table({{192U, 0U, 192U},
                                         {0U, 5U, 192U}})});
        const auto frame = make_constant_frame(0U, false, 1U);
        blocks.push_back({1U, true, {}});
        std::vector<std::uint8_t> full = build_stream(blocks, frame);
        const auto report = flac_audit::audit_flac(full);
        expect_status(report, flac_audit::Status::SeekTableNotSorted);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 192U)});
        blocks.push_back(
            {3U, false, make_seek_table({{0U, 11U, 192U}})});
        blocks.push_back({1U, true, {}});
        const auto frame = make_constant_frame(0U, false, 1U);
        expect_status(flac_audit::audit_flac(build_stream(blocks, frame)),
                      flac_audit::Status::SeekTableOffsetOutOfRange);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        blocks.push_back({3U, false, std::vector<std::uint8_t>(17U, 0U)});
        blocks.push_back({1U, true, {}});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::InvalidSeekTableLength);
    }
}

void test_internal_block_bounds() {
    {
        const std::vector<std::uint8_t> overflow = {0xFFU, 0xFFU, 0xFFU,
                                                    0xFFU};
        expect_status(
            flac_audit::audit_flac(
                metadata_only_stream({{4U, true, overflow}})),
            flac_audit::Status::VorbisCommentOverflow);
    }
    {
        std::vector<std::uint8_t> truncated =
            make_vorbis_comment("vendor", {"A=1"});
        truncated.pop_back();
        expect_status(
            flac_audit::audit_flac(
                metadata_only_stream({{4U, true, truncated}})),
            flac_audit::Status::VorbisCommentOverflow);
    }
    {
        const std::vector<std::uint8_t> image(4U, 7U);
        std::vector<std::uint8_t> picture =
            make_picture("image/png", "x", 1U, 1U, image);
        const std::size_t image_length_offset =
            picture.size() - image.size() - 4U;
        picture[image_length_offset] = 0xFFU;
        expect_status(
            flac_audit::audit_flac(
                metadata_only_stream({{6U, true, picture}})),
            flac_audit::Status::MalformedPicture);
    }
    {
        std::vector<std::uint8_t> picture = make_picture(
            "image/png", "x", 1U, 1U, std::vector<std::uint8_t>(4U, 7U));
        picture[4] = 0xFFU;
        picture[5] = 0xFFU;
        picture[6] = 0xFFU;
        picture[7] = 0xFFU;
        expect_status(
            flac_audit::audit_flac(
                metadata_only_stream({{6U, true, picture}})),
            flac_audit::Status::MalformedPicture);
    }
    {
        const auto picture = make_picture(
            "image/png", "huge", 10001U, 10001U,
            std::vector<std::uint8_t>(4U, 7U));
        expect_status(
            flac_audit::audit_flac(
                metadata_only_stream({{6U, true, picture}})),
            flac_audit::Status::PictureTooLarge);
    }
}

void test_frame_header_failures() {
    const ValidStream valid = make_valid_stream();
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes[valid.audio_offset + 2U] =
            static_cast<std::uint8_t>(bytes[valid.audio_offset + 2U] & 0x0FU);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::ReservedFrameHeader);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes[valid.audio_offset + 2U] = static_cast<std::uint8_t>(
            (bytes[valid.audio_offset + 2U] & 0xF0U) | 0x0FU);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::ReservedFrameHeader);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes[valid.audio_offset + 3U] = static_cast<std::uint8_t>(
            (bytes[valid.audio_offset + 3U] & 0xF1U) | (3U << 1U));
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::ReservedFrameHeader);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes[valid.audio_offset + 4U] = 0xC2U;
        bytes[valid.audio_offset + 5U] = 0x00U;
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::InvalidFrameHeaderUtf8);
    }
}

void test_frame_crc_and_tail_failures() {
    const ValidStream valid = make_valid_stream();
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes[valid.audio_offset + 5U] =
            static_cast<std::uint8_t>(bytes[valid.audio_offset + 5U] ^ 0x01U);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::FrameHeaderCrcMismatch);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        const std::size_t footer = valid.audio_offset +
                                   valid.first_frame_size - 1U;
        bytes[footer] = static_cast<std::uint8_t>(bytes[footer] ^ 0x01U);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::FrameCrcMismatch);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes.pop_back();
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::FrameTruncated);
    }
    {
        std::vector<std::uint8_t> bytes = valid.bytes;
        bytes.push_back(0x7FU);
        bytes.push_back(0x7FU);
        const auto report = flac_audit::audit_flac(bytes);
        CHECK(!report.ok());
        expect_status(report, flac_audit::Status::InvalidFrameSync);
    }
}

void test_magic_and_metadata_chain_failures() {
    {
        const std::vector<std::uint8_t> id3 = {'I', 'D', '3', 4U, 0U, 0U,
                                               0U, 0U, 0U, 0U, 'f', 'L',
                                               'a', 'C'};
        expect_status(flac_audit::audit_flac(id3),
                      flac_audit::Status::ForbiddenId3v2);
    }
    {
        const std::vector<std::uint8_t> bad = {'f', 'L', 'a', 'c'};
        expect_status(flac_audit::audit_flac(bad),
                      flac_audit::Status::InvalidMagic);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back(
            {0U, false,
             make_stream_info(192U, 192U, 0U, 0U, 44100U, 1U, 16U, 0U)});
        const auto bytes = build_stream(blocks);
        expect_status(flac_audit::audit_flac(bytes),
                      flac_audit::Status::MissingLastMetadataBlock);
    }
    {
        std::vector<Block> blocks;
        blocks.push_back({4U, true, make_vorbis_comment("v", {})});
        expect_status(flac_audit::audit_flac(build_stream(blocks)),
                      flac_audit::Status::FirstBlockNotStreamInfo);
    }
}

void test_mutation_robustness() {
    const ValidStream valid = make_valid_stream();
    std::uint32_t state = 0x1D2C3B4AU;
    for (unsigned iteration = 0; iteration < 500U; ++iteration) {
        std::vector<std::uint8_t> bytes = valid.bytes;
        for (unsigned mutation = 0; mutation < 4U; ++mutation) {
            state ^= state << 13U;
            state ^= state >> 17U;
            state ^= state << 5U;
            if (!bytes.empty()) {
                const std::size_t position =
                    static_cast<std::size_t>(state) % bytes.size();
                bytes[position] = static_cast<std::uint8_t>(
                    bytes[position] ^
                    static_cast<std::uint8_t>((state >> 24U) | 1U));
            }
        }
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        if ((iteration % 3U) == 0U && !bytes.empty()) {
            bytes.resize(static_cast<std::size_t>(state) % bytes.size());
        }
        (void)flac_audit::audit_flac(bytes);
    }
}

}  // namespace

int main() {
    test_crc_vectors();
    test_valid_fixed_and_variable_streams();
    test_compound_subframes();
    test_smaller_final_frame();
    test_duplicate_and_reserved_metadata();
    test_streaminfo_limits();
    test_seek_table_failures();
    test_internal_block_bounds();
    test_frame_header_failures();
    test_frame_crc_and_tail_failures();
    test_magic_and_metadata_chain_failures();
    test_mutation_robustness();

    if (failures != 0) {
        std::fprintf(stderr, "%d test checks failed\n", failures);
        return 1;
    }
    std::printf("all FLAC audit tests passed\n");
    return 0;
}
