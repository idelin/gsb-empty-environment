#include "zstd_stream_decoder.hpp"

#include <array>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <span>
#include <string_view>
#include <type_traits>

namespace {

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

void print_event(const zstd_stream::Event& event, bool print_payload) {
    std::visit(
        [&](const auto& value) {
            using T = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<T, zstd_stream::FrameHeaderInfo>) {
                std::printf(
                    "FRAME_HEADER frame=%llu descriptor=%u window=%llu "
                    "checksum=%d content_size=%llu has_content_size=%d "
                    "dictionary_id=%u header_size=%u\n",
                    static_cast<unsigned long long>(value.frame_offset),
                    static_cast<unsigned>(value.descriptor),
                    static_cast<unsigned long long>(value.window_limit),
                    value.content_checksum ? 1 : 0,
                    static_cast<unsigned long long>(value.content_size),
                    value.has_content_size ? 1 : 0,
                    static_cast<unsigned>(value.dictionary_id),
                    static_cast<unsigned>(value.header_size));
            } else if constexpr (std::is_same_v<
                                     T, zstd_stream::SkippableFrameInfo>) {
                std::printf(
                    "SKIPPABLE_FRAME frame=%llu offset=%llu size=%llu\n",
                    static_cast<unsigned long long>(value.frame_offset),
                    static_cast<unsigned long long>(value.payload_offset),
                    static_cast<unsigned long long>(value.payload_size));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::BlockHeaderInfo>) {
                std::printf(
                    "BLOCK frame=%llu index=%u offset=%llu type=%s "
                    "block_size=%u payload_offset=%llu payload_size=%llu "
                    "last=%d decoded_size=%llu decoded_known=%d\n",
                    static_cast<unsigned long long>(value.frame_offset),
                    static_cast<unsigned>(value.block_index),
                    static_cast<unsigned long long>(value.header_offset),
                    block_type_name(value.type),
                    static_cast<unsigned>(value.block_size),
                    static_cast<unsigned long long>(value.payload_offset),
                    static_cast<unsigned long long>(value.payload_size),
                    value.last_block ? 1 : 0,
                    static_cast<unsigned long long>(value.decoded_size),
                    value.has_decoded_size ? 1 : 0);
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::PayloadSlice>) {
                if (print_payload) {
                    std::printf(
                        "PAYLOAD frame=%llu index=%u offset=%llu "
                        "block_offset=%llu length=%zu final=%d\n",
                        static_cast<unsigned long long>(value.frame_offset),
                        static_cast<unsigned>(value.block_index),
                        static_cast<unsigned long long>(value.offset),
                        static_cast<unsigned long long>(value.block_offset),
                        value.data.size(), value.final_slice ? 1 : 0);
                }
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::ChecksumInfo>) {
                std::printf(
                    "CHECKSUM frame=%llu offset=%llu size=%u\n",
                    static_cast<unsigned long long>(value.frame_offset),
                    static_cast<unsigned long long>(value.offset),
                    static_cast<unsigned>(value.size));
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::FrameEndInfo>) {
                std::printf(
                    "FRAME_END frame=%llu end=%llu decoded_size=%llu "
                    "decoded_known=%d checksum=%d\n",
                    static_cast<unsigned long long>(value.frame_offset),
                    static_cast<unsigned long long>(value.end_offset),
                    static_cast<unsigned long long>(value.decoded_size),
                    value.decoded_size_known ? 1 : 0,
                    value.had_checksum ? 1 : 0);
            } else if constexpr (std::is_same_v<T,
                                                zstd_stream::ErrorInfo>) {
                std::fprintf(stderr, "ERROR code=%s offset=%llu message=%s\n",
                             error_name(value.code),
                             static_cast<unsigned long long>(value.offset),
                             value.message);
            }
        },
        event);
}

} // namespace

int main(int argc, char** argv) {
    const char* path = nullptr;
    bool print_payload = false;
    for (int i = 1; i < argc; ++i) {
        const std::string_view arg = argv[i];
        if (arg == "--payload") {
            print_payload = true;
        } else if (arg == "--help" || arg == "-h") {
            std::printf("usage: %s [--payload] [FILE]\n", argv[0]);
            return 0;
        } else if (path == nullptr) {
            path = argv[i];
        } else {
            std::fprintf(stderr, "usage: %s [--payload] [FILE]\n", argv[0]);
            return 2;
        }
    }

    zstd_stream::StreamDecoder decoder(
        [&](const zstd_stream::Event& event) { print_event(event, print_payload); });

    std::ifstream file;
    std::istream* stream = &std::cin;
    if (path != nullptr) {
        file.open(path, std::ios::binary);
        if (!file) {
            std::fprintf(stderr, "cannot open %s\n", path);
            return 2;
        }
        stream = &file;
    }

    std::array<std::uint8_t, 4096> buffer{};
    while (stream->good()) {
        stream->read(reinterpret_cast<char*>(buffer.data()),
                     static_cast<std::streamsize>(buffer.size()));
        const std::size_t got =
            static_cast<std::size_t>(stream->gcount());
        if (got != 0) {
            (void)decoder.feed(std::span<const std::uint8_t>(buffer.data(), got));
            if (decoder.failed()) {
                break;
            }
        }
    }

    (void)decoder.finish();
    if (decoder.failed()) {
        return 1;
    }
    return 0;
}
