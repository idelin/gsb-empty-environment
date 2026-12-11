#include <nitf/decoder.hpp>

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <span>
#include <string>
#include <vector>

namespace {

std::string json_escape(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 8U);
    for (char character : value) {
        const auto unsigned_character = static_cast<unsigned char>(character);
        switch (character) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (unsigned_character < 0x20U) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", unsigned_character);
                result += buffer;
            } else {
                result.push_back(character);
            }
        }
    }
    return result;
}

std::string hex_encode(std::span<const std::byte> bytes) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.resize(bytes.size() * 2U);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto value = static_cast<unsigned char>(bytes[i]);
        result[i * 2U] = digits[value >> 4U];
        result[i * 2U + 1U] = digits[value & 0x0fU];
    }
    return result;
}

std::string ascii_preview(std::span<const std::byte> bytes, std::size_t limit = 64U) {
    std::string result;
    const std::size_t count = std::min(bytes.size(), limit);
    for (std::size_t i = 0; i < count; ++i) {
        const auto value = static_cast<unsigned char>(bytes[i]);
        result.push_back(std::isprint(value) ? static_cast<char>(value) : '.');
    }
    if (bytes.size() > limit) {
        result += "...";
    }
    return result;
}

struct DumpState {
    bool json = false;
    std::uint64_t data_bytes = 0;
    std::uint64_t data_blocks = 0;
    std::uint32_t current_segment = 0;
    nitf::SegmentKind current_kind = nitf::SegmentKind::Image;
};

void print_json_event(const nitf::Event& event) {
    std::cout << "{\"type\":\"" << nitf::to_string(event.kind) << "\""
              << ",\"offset\":" << event.offset;

    if (event.kind == nitf::EventKind::FileHeader) {
        const auto& header = event.file_header;
        std::cout << ",\"profile\":\"" << json_escape(header.profile) << '"'
                  << ",\"version\":\"" << json_escape(header.version) << '"'
                  << ",\"file_length\":" << header.file_length
                  << ",\"header_length\":" << header.header_length
                  << ",\"counts\":[" << header.counts[0] << ',' << header.counts[1] << ','
                  << header.counts[2] << ',' << header.counts[3] << ',' << header.counts[4]
                  << ']';
    } else if (event.kind == nitf::EventKind::DirectoryEntry) {
        const auto& entry = event.directory;
        std::cout << ",\"segment\":\"" << nitf::to_string(entry.kind) << '"'
                  << ",\"index\":" << entry.index
                  << ",\"header_offset\":" << entry.header_offset
                  << ",\"header_length\":" << entry.header_length
                  << ",\"data_offset\":" << entry.data_offset
                  << ",\"data_length\":" << entry.data_length;
    } else if (event.kind == nitf::EventKind::SegmentStart ||
               event.kind == nitf::EventKind::SegmentEnd) {
        const auto& segment = event.segment;
        std::cout << ",\"segment\":\"" << nitf::to_string(segment.kind) << '"'
                  << ",\"index\":" << segment.index
                  << ",\"header_length\":" << segment.header_length
                  << ",\"data_length\":" << segment.data_length
                  << ",\"identifier\":\"" << json_escape(segment.identifier) << '"';
    } else if (event.kind == nitf::EventKind::Tre) {
        const auto& tre = event.tre;
        std::cout << ",\"location\":\"" << json_escape(tre.location) << '"'
                  << ",\"tag\":\"" << json_escape(tre.tag) << '"'
                  << ",\"length_offset\":" << tre.length_offset
                  << ",\"payload_offset\":" << tre.payload_offset
                  << ",\"length\":" << tre.length
                  << ",\"payload_hex\":\"" << hex_encode(tre.payload) << '"';
    } else if (event.kind == nitf::EventKind::Data) {
        std::cout << ",\"segment\":\"" << nitf::to_string(event.data.kind) << '"'
                  << ",\"index\":" << event.data.segment_index
                  << ",\"segment_offset\":" << event.data.segment_offset
                  << ",\"bytes\":" << event.data.bytes.size()
                  << ",\"last\":" << (event.data.last ? "true" : "false");
    } else if (event.kind == nitf::EventKind::Error) {
        std::cout << ",\"code\":\"" << nitf::to_string(event.error.code) << '"'
                  << ",\"field_end\":" << event.error.field_end
                  << ",\"expected\":" << event.error.expected
                  << ",\"actual\":" << event.error.actual
                  << ",\"message\":\"" << json_escape(event.error.message) << '"';
    } else if (event.kind == nitf::EventKind::Recovery) {
        std::cout << ",\"previous_code\":\"" << nitf::to_string(event.recovery.previous_code)
                  << "\""
                  << ",\"message\":\"" << json_escape(event.recovery.message) << '"';
    }
    std::cout << "}\n";
}

void print_human_event(const nitf::Event& event, DumpState& state) {
    switch (event.kind) {
    case nitf::EventKind::DocumentStart:
        std::cout << "document start at offset " << event.offset << '\n';
        break;
    case nitf::EventKind::FileHeader:
        std::cout << "file header " << event.file_header.profile << ' '
                  << event.file_header.version << " HL=" << event.file_header.header_length
                  << " FL=" << event.file_header.file_length
                  << " counts=(" << event.file_header.counts[0] << ','
                  << event.file_header.counts[1] << ',' << event.file_header.counts[2] << ','
                  << event.file_header.counts[3] << ',' << event.file_header.counts[4] << ")\n";
        break;
    case nitf::EventKind::DirectoryEntry:
        std::cout << "directory " << nitf::to_string(event.directory.kind) << '#'
                  << event.directory.index << " header@" << event.directory.header_offset
                  << " len=" << event.directory.header_length << " data@"
                  << event.directory.data_offset << " len=" << event.directory.data_length
                  << '\n';
        break;
    case nitf::EventKind::SegmentStart:
        state.current_kind = event.segment.kind;
        state.current_segment = event.segment.index;
        state.data_bytes = 0;
        state.data_blocks = 0;
        std::cout << "segment start " << nitf::to_string(event.segment.kind) << '#'
                  << event.segment.index << " marker=" << event.segment.marker
                  << " id='" << event.segment.identifier << "' data_length="
                  << event.segment.data_length << '\n';
        break;
    case nitf::EventKind::Tre:
        std::cout << "  TRE " << event.tre.tag << " location=" << event.tre.location
                  << " offset=" << event.tre.tag_offset
                  << " cel_offset=" << event.tre.length_offset
                  << " length=" << event.tre.length
                  << " payload='" << ascii_preview(event.tre.payload) << "'\n";
        break;
    case nitf::EventKind::Data:
        state.data_bytes += event.data.bytes.size();
        ++state.data_blocks;
        break;
    case nitf::EventKind::SegmentEnd:
        std::cout << "segment end " << nitf::to_string(event.segment.kind) << '#'
                  << event.segment.index << " passthrough_bytes=" << state.data_bytes
                  << " blocks=" << state.data_blocks << '\n';
        break;
    case nitf::EventKind::DocumentEnd:
        std::cout << "document end at offset " << event.offset << '\n';
        break;
    case nitf::EventKind::Error:
        std::cerr << "ERROR " << nitf::to_string(event.error.code) << " at offset "
                  << event.error.offset << ": " << event.error.message << '\n';
        break;
    case nitf::EventKind::Recovery:
        std::cerr << "RECOVERY at offset " << event.offset << " after "
                  << nitf::to_string(event.recovery.previous_code) << '\n';
        break;
    default:
        break;
    }
}

void usage(const char* program) {
    std::cerr << "Usage: " << program
              << " [--json] [--chunk-size BYTES] [--block-size BYTES] <nitf-file|->\n";
}

} // namespace

int main(int argc, char** argv) {
    bool json = false;
    std::size_t chunk_size = 1U << 20;
    std::size_t block_size = 64U * 1024U;
    std::string path;

    for (int i = 1; i < argc; ++i) {
        const std::string argument = argv[i];
        if (argument == "--json") {
            json = true;
        } else if (argument == "--chunk-size" && i + 1 < argc) {
            chunk_size = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "--block-size" && i + 1 < argc) {
            block_size = static_cast<std::size_t>(std::stoull(argv[++i]));
        } else if (argument == "-h" || argument == "--help") {
            usage(argv[0]);
            return 0;
        } else if (path.empty()) {
            path = argument;
        } else {
            usage(argv[0]);
            return 2;
        }
    }

    if (path.empty()) {
        usage(argv[0]);
        return 2;
    }

    std::ifstream file;
    std::istream* input = &std::cin;
    if (path != "-") {
        file.open(path, std::ios::binary);
        if (!file) {
            std::cerr << "cannot open NITF file: " << path << '\n';
            return 2;
        }
        input = &file;
    }

    nitf::Options options;
    options.data_block_size = block_size;
    DumpState state;
    state.json = json;

    nitf::Decoder decoder(
        [&](const nitf::Event& event) {
            if (json) {
                print_json_event(event);
            } else {
                print_human_event(event, state);
            }
        },
        options);

    std::vector<std::byte> buffer(chunk_size == 0 ? 1U : chunk_size);
    while (*input) {
        input->read(reinterpret_cast<char*>(buffer.data()),
                    static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input->gcount();
        if (count > 0) {
            decoder.feed(std::span<const std::byte>(buffer.data(),
                                                     static_cast<std::size_t>(count)));
        }
        if (input->eof()) {
            break;
        }
    }

    const nitf::DecodeStats stats = decoder.finish();
    if (json) {
        std::cout << "{\"type\":\"stats\",\"outcome\":\""
                  << nitf::to_string(stats.outcome) << "\",\"bytes_fed\":"
                  << stats.bytes_fed << ",\"documents\":" << stats.documents
                  << ",\"tre_count\":" << stats.tre_count
                  << ",\"data_bytes\":" << stats.data_bytes
                  << ",\"error_count\":" << stats.error_count
                  << ",\"recovery_count\":" << stats.recovery_count << "}\n";
    } else {
        std::cerr << "outcome=" << nitf::to_string(stats.outcome)
                  << " bytes=" << stats.bytes_fed << " documents=" << stats.documents
                  << " TREs=" << stats.tre_count << " data_bytes=" << stats.data_bytes
                  << " errors=" << stats.error_count
                  << " recoveries=" << stats.recovery_count << '\n';
    }

    return stats.outcome == nitf::FinishOutcome::Failed ||
                   stats.outcome == nitf::FinishOutcome::Truncated
               ? 1
               : 0;
}
