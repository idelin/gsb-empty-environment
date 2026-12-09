#include "grib2/stream_parser.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#if defined(__APPLE__) || defined(__linux__)
#include <sys/resource.h>
#endif

namespace {

using grib2::BitmapInfo;
using grib2::DataRepresentationInfo;
using grib2::EventObserver;
using grib2::GridDefinitionInfo;
using grib2::GridValueBatch;
using grib2::IdentificationInfo;
using grib2::MessageBeginInfo;
using grib2::MessageEndInfo;
using grib2::ProductDefinitionInfo;
using grib2::SectionInfo;
using grib2::Grib2StreamParser;
using grib2::GribError;

std::uint32_t float_bits(float value) {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

std::uint64_t max_rss_kib() {
#if defined(__APPLE__) || defined(__linux__)
    struct rusage usage {};
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
#if defined(__APPLE__)
        return static_cast<std::uint64_t>(usage.ru_maxrss) / 1024ULL;
#else
        return static_cast<std::uint64_t>(usage.ru_maxrss);
#endif
    }
#endif
    return 0;
}

class SummaryObserver : public EventObserver {
public:
    std::uint64_t message_begins = 0;
    std::uint64_t message_ends = 0;
    std::uint64_t sections[8] = {};
    std::uint64_t identification_sections = 0;
    std::uint64_t grid_definitions = 0;
    std::uint64_t grid_reuses = 0;
    std::uint64_t product_definitions = 0;
    std::uint64_t data_representations = 0;
    std::uint64_t bitmap_embedded = 0;
    std::uint64_t bitmap_reused = 0;
    std::uint64_t bitmap_absent = 0;
    std::uint64_t value_batches = 0;
    std::uint64_t decoded_values = 0;
    std::uint64_t index_checksum = 0;
    std::uint64_t value_bit_checksum = 0;

    void on_message_begin(const MessageBeginInfo&) override { ++message_begins; }
    void on_message_end(const MessageEndInfo&) override { ++message_ends; }

    void on_section_header(const SectionInfo& section) override {
        if (section.number >= 1 && section.number <= 7) {
            ++sections[section.number];
        }
    }

    void on_identification(const IdentificationInfo&, const SectionInfo&) override {
        ++identification_sections;
    }

    void on_grid_definition(const GridDefinitionInfo&, const SectionInfo&) override {
        ++grid_definitions;
    }

    void on_grid_reused(const GridDefinitionInfo&, const SectionInfo&) override {
        ++grid_reuses;
    }

    void on_product_definition(const ProductDefinitionInfo&, const SectionInfo&) override {
        ++product_definitions;
    }

    void on_data_representation(const DataRepresentationInfo&,
                                 const SectionInfo&) override {
        ++data_representations;
    }

    void on_bitmap(const BitmapInfo& bitmap, const SectionInfo&) override {
        if (bitmap.kind == grib2::BitmapKind::Embedded) {
            ++bitmap_embedded;
        } else if (bitmap.kind == grib2::BitmapKind::ReusedPrevious) {
            ++bitmap_reused;
        } else {
            ++bitmap_absent;
        }
    }

    void on_grid_values(const GridValueBatch& batch) override {
        ++value_batches;
        decoded_values += static_cast<std::uint64_t>(batch.values.size());
        for (std::size_t i = 0; i < batch.values.size(); ++i) {
            index_checksum += static_cast<std::uint64_t>(batch.grid_index(i));
            value_bit_checksum += static_cast<std::uint64_t>(float_bits(batch.values[i]));
        }
    }
};

std::string json_escape(const std::string& value) {
    std::string result;
    result.reserve(value.size() + 8);
    for (char c : value) {
        if (c == '"' || c == '\\') {
            result.push_back('\\');
            result.push_back(c);
        } else if (static_cast<unsigned char>(c) < 0x20) {
            result.push_back(' ');
        } else {
            result.push_back(c);
        }
    }
    return result;
}

int print_error(const GribError& error) {
    std::cerr << "{\"ok\":false,\"error_code\":\"" << grib2::error_code_name(error.code)
              << "\",\"offset\":" << error.offset
              << ",\"related_offset\":" << error.related_offset
              << ",\"message\":\"" << json_escape(error.message) << "\"}\n";
    return 2;
}

int summarize_file(const std::string& path, std::size_t chunk_size) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        std::cerr << "cannot open input file: " << path << '\n';
        return 1;
    }

    std::vector<std::uint8_t> buffer(chunk_size);
    SummaryObserver observer;
    Grib2StreamParser parser(&observer);
    std::uint64_t bytes_read = 0;

    const auto start = std::chrono::steady_clock::now();
    while (input) {
        input.read(reinterpret_cast<char*>(buffer.data()),
                   static_cast<std::streamsize>(buffer.size()));
        const std::streamsize read_count = input.gcount();
        if (read_count <= 0) {
            break;
        }
        bytes_read += static_cast<std::uint64_t>(read_count);
        GribError error = parser.feed(buffer.data(), static_cast<std::size_t>(read_count));
        if (error) {
            return print_error(error);
        }
    }

    GribError finish_error = parser.finish();
    if (finish_error) {
        return print_error(finish_error);
    }
    const auto finish = std::chrono::steady_clock::now();
    const double elapsed_seconds =
        std::chrono::duration<double>(finish - start).count();
    const double megabytes = static_cast<double>(bytes_read) / (1024.0 * 1024.0);
    const double throughput_mib_s = elapsed_seconds > 0.0 ? megabytes / elapsed_seconds : 0.0;

    std::cout << "{\n";
    std::cout << "  \"ok\": true,\n";
    std::cout << "  \"path\": \"" << json_escape(path) << "\",\n";
    std::cout << "  \"bytes\": " << bytes_read << ",\n";
    std::cout << "  \"elapsed_seconds\": " << elapsed_seconds << ",\n";
    std::cout << "  \"throughput_mib_s\": " << throughput_mib_s << ",\n";
    std::cout << "  \"max_rss_kib\": " << max_rss_kib() << ",\n";
    std::cout << "  \"messages_begin\": " << observer.message_begins << ",\n";
    std::cout << "  \"messages_end\": " << observer.message_ends << ",\n";
    std::cout << "  \"sections\": [";
    for (std::size_t i = 1; i <= 7; ++i) {
        if (i > 1) {
            std::cout << ',';
        }
        std::cout << observer.sections[i];
    }
    std::cout << "],\n";
    std::cout << "  \"identification\": " << observer.identification_sections << ",\n";
    std::cout << "  \"grid_definitions\": " << observer.grid_definitions << ",\n";
    std::cout << "  \"grid_reuses\": " << observer.grid_reuses << ",\n";
    std::cout << "  \"product_definitions\": " << observer.product_definitions << ",\n";
    std::cout << "  \"data_representations\": " << observer.data_representations << ",\n";
    std::cout << "  \"bitmap_embedded\": " << observer.bitmap_embedded << ",\n";
    std::cout << "  \"bitmap_reused\": " << observer.bitmap_reused << ",\n";
    std::cout << "  \"bitmap_absent\": " << observer.bitmap_absent << ",\n";
    std::cout << "  \"value_batches\": " << observer.value_batches << ",\n";
    std::cout << "  \"decoded_values\": " << observer.decoded_values << ",\n";
    std::cout << "  \"index_checksum\": " << observer.index_checksum << ",\n";
    std::cout << "  \"value_bit_checksum\": " << observer.value_bit_checksum << "\n";
    std::cout << "}\n";
    return 0;
}

class SampleWriter {
public:
    std::vector<std::uint8_t> data;

    void u8(std::uint8_t value) { data.push_back(value); }
    void u16(std::uint16_t value) {
        u8(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
        u8(static_cast<std::uint8_t>(value & 0xFFU));
    }
    void u32(std::uint32_t value) {
        u8(static_cast<std::uint8_t>((value >> 24) & 0xFFU));
        u8(static_cast<std::uint8_t>((value >> 16) & 0xFFU));
        u8(static_cast<std::uint8_t>((value >> 8) & 0xFFU));
        u8(static_cast<std::uint8_t>(value & 0xFFU));
    }
    void u64(std::uint64_t value) {
        for (int shift = 56; shift >= 0; shift -= 8) {
            u8(static_cast<std::uint8_t>((value >> shift) & 0xFFU));
        }
    }
    void i16(std::int16_t value) { u16(static_cast<std::uint16_t>(value)); }
    void i32(std::int32_t value) { u32(static_cast<std::uint32_t>(value)); }
    void f32(float value) {
        std::uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        u32(bits);
    }
    void patch_u64(std::size_t offset, std::uint64_t value) {
        for (int i = 0; i < 8; ++i) {
            data[offset + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>((value >> (56 - 8 * i)) & 0xFFU);
        }
    }
};

std::vector<std::uint8_t> pack_sample_values(std::uint32_t point_count,
                                               std::uint8_t width) {
    std::vector<std::uint8_t> packed;
    std::uint64_t accumulator = 0;
    unsigned valid_bits = 0;
    const std::uint64_t mask = (width == 64U) ? ~std::uint64_t{0}
                                               : ((std::uint64_t{1} << width) - 1U);
    for (std::uint32_t i = 0; i < point_count; ++i) {
        const std::uint64_t value = static_cast<std::uint64_t>(i * 1103515245U + 12345U) & mask;
        accumulator = (accumulator << width) | value;
        valid_bits += width;
        while (valid_bits >= 8U) {
            const unsigned shift = valid_bits - 8U;
            packed.push_back(static_cast<std::uint8_t>((accumulator >> shift) & 0xFFU));
            valid_bits -= 8U;
            accumulator = (valid_bits == 0)
                              ? 0
                              : (accumulator & ((std::uint64_t{1} << valid_bits) - 1U));
        }
    }
    if (valid_bits != 0) {
        packed.push_back(static_cast<std::uint8_t>((accumulator << (8U - valid_bits)) & 0xFFU));
    }
    return packed;
}

std::vector<std::uint8_t> build_sample_message(std::uint32_t point_count,
                                                 std::uint8_t width, bool embedded_bitmap) {
    SampleWriter writer;
    writer.u8('G');
    writer.u8('R');
    writer.u8('I');
    writer.u8('B');
    writer.u16(0);
    writer.u8(0);
    writer.u8(2);
    const std::size_t length_field = writer.data.size();
    writer.u64(0);

    const std::size_t section1 = writer.data.size();
    writer.u32(21);
    writer.u8(1);
    writer.u16(7);
    writer.u16(0);
    writer.u8(2);
    writer.u8(0);
    writer.u8(1);
    writer.u16(2026);
    writer.u8(12);
    writer.u8(10);
    writer.u8(2);
    writer.u8(0);
    writer.u8(0);
    writer.u8(1);
    writer.u8(0);
    (void)section1;

    writer.u32(72);
    writer.u8(3);
    writer.u8(0);
    writer.u32(point_count);
    writer.u8(0);
    writer.u8(0);
    writer.u16(0);
    writer.u8(0);
    writer.u8(0);
    writer.u32(0);
    writer.u8(0);
    writer.u32(0);
    writer.u8(0);
    writer.u32(0);
    writer.u32(point_count);
    writer.u32(1);
    writer.u32(0);
    writer.u32(0);
    writer.i32(0);
    writer.i32(0);
    writer.u8(0x40);
    writer.i32(0);
    writer.i32(0);
    writer.i32(1000000);
    writer.i32(1000000);
    writer.u8(0x40);

    writer.u32(34);
    writer.u8(4);
    writer.u16(0);
    writer.u16(0);
    writer.u8(0);
    writer.u8(0);
    writer.u8(0);
    writer.u8(0);
    writer.u8(0);
    writer.u16(0);
    writer.u8(0);
    writer.u8(1);
    writer.u32(0);
    writer.u8(1);
    writer.u8(0);
    writer.i32(0);
    writer.u8(255);
    writer.u8(0);
    writer.i32(0);

    const std::vector<std::uint8_t> packed = pack_sample_values(point_count, width);
    writer.u32(static_cast<std::uint32_t>(21));
    writer.u8(5);
    writer.u32(point_count);
    writer.u16(0);
    writer.f32(0.0F);
    writer.i16(0);
    writer.i16(0);
    writer.u8(width);
    writer.u8(0);

    writer.u32(static_cast<std::uint32_t>(6 + (embedded_bitmap ? (point_count + 7U) / 8U : 0U)));
    writer.u8(6);
    writer.u8(embedded_bitmap ? 0 : 255);
    if (embedded_bitmap) {
        const std::uint32_t bitmap_bytes = (point_count + 7U) / 8U;
        for (std::uint32_t i = 0; i < bitmap_bytes; ++i) {
            writer.u8(0xFF);
        }
    }

    writer.u32(static_cast<std::uint32_t>(5 + packed.size()));
    writer.u8(7);
    for (std::uint8_t byte : packed) {
        writer.u8(byte);
    }

    writer.u8(0x37);
    writer.u8(0x37);
    writer.u8(0x37);
    writer.u8(0x37);
    writer.patch_u64(length_field, writer.data.size());
    return std::move(writer.data);
}

int generate_sample(const std::string& path, std::uint32_t messages,
                   std::uint32_t points, std::uint8_t width, bool embedded_bitmap) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        std::cerr << "cannot create output file: " << path << '\n';
        return 1;
    }
    const std::vector<std::uint8_t> message =
        build_sample_message(points, width, embedded_bitmap);
    for (std::uint32_t message_index = 0; message_index < messages; ++message_index) {
        output.write(reinterpret_cast<const char*>(message.data()),
                     static_cast<std::streamsize>(message.size()));
        if (!output) {
            std::cerr << "failed writing sample\n";
            return 1;
        }
    }
    output.close();
    std::cout << "wrote " << messages << " message(s), " << message.size() * messages
              << " bytes to " << path << '\n';
    return 0;
}

void print_usage(const char* program) {
    std::cerr << "usage:\n"
              << "  " << program << " summary <grib2-file> [--chunk=BYTES]\n"
              << "  " << program << " generate <output> [--messages=N] [--points=N]\n"
              << "                         [--width=W] [--bitmap=none|embedded]\n";
}

std::size_t parse_size_option(const std::string& value, std::size_t fallback) {
    try {
        return static_cast<std::size_t>(std::stoull(value));
    } catch (...) {
        return fallback;
    }
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const std::string command = argv[1];
    if (command == "summary" || command == "bench") {
        if (argc < 3) {
            print_usage(argv[0]);
            return 1;
        }
        std::size_t chunk_size = 1U * 1024U * 1024U;
        for (int i = 3; i < argc; ++i) {
            const std::string option = argv[i];
            const std::string prefix = "--chunk=";
            if (option.rfind(prefix, 0) == 0) {
                chunk_size = parse_size_option(option.substr(prefix.size()), chunk_size);
            }
        }
        chunk_size = std::max<std::size_t>(4096, chunk_size);
        return summarize_file(argv[2], chunk_size);
    }

    if (command == "generate") {
        if (argc < 3) {
            print_usage(argv[0]);
            return 1;
        }
        std::uint32_t messages = 1;
        std::uint32_t points = 1024;
        std::uint8_t width = 16;
        bool embedded_bitmap = false;
        for (int i = 3; i < argc; ++i) {
            const std::string option = argv[i];
            if (option.rfind("--messages=", 0) == 0) {
                messages = static_cast<std::uint32_t>(
                    parse_size_option(option.substr(11), messages));
            } else if (option.rfind("--points=", 0) == 0) {
                points = static_cast<std::uint32_t>(
                    parse_size_option(option.substr(9), points));
            } else if (option.rfind("--width=", 0) == 0) {
                width = static_cast<std::uint8_t>(parse_size_option(option.substr(8), width));
            } else if (option == "--bitmap=embedded") {
                embedded_bitmap = true;
            } else if (option == "--bitmap=none") {
                embedded_bitmap = false;
            }
        }
        if (width == 0 || width > 64 || points == 0 || messages == 0) {
            std::cerr << "invalid generate options\n";
            return 1;
        }
        return generate_sample(argv[2], messages, points, width, embedded_bitmap);
    }

    print_usage(argv[0]);
    return 1;
}
