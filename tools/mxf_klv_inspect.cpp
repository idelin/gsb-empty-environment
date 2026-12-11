#include "mxf_klv/mxf_klv.hpp"

#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <cstdlib>
#include <sstream>
#include <string>
#include <vector>

using namespace mxf_klv;

namespace {

std::string json_escape(std::string_view value) {
    std::string result;
    result.reserve(value.size() + 8);
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': result += "\\\""; break;
        case '\\': result += "\\\\"; break;
        case '\b': result += "\\b"; break;
        case '\f': result += "\\f"; break;
        case '\n': result += "\\n"; break;
        case '\r': result += "\\r"; break;
        case '\t': result += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buffer[8];
                std::snprintf(buffer, sizeof(buffer), "\\u%04x", ch);
                result += buffer;
            } else {
                result.push_back(static_cast<char>(ch));
            }
        }
    }
    return result;
}

std::string hex_string(const std::span<const Byte> data) {
    static constexpr char digits[] = "0123456789abcdef";
    std::string result;
    result.reserve(data.size() * 2);
    for (Byte value : data) {
        result.push_back(digits[value >> 4]);
        result.push_back(digits[value & 0x0F]);
    }
    return result;
}

std::string tag_hex(std::uint16_t tag) {
    std::ostringstream out;
    out << "0x" << std::hex << std::setw(4) << std::setfill('0') << tag;
    return out.str();
}

std::uint64_t fnv1a64(const std::span<const Byte> data) {
    std::uint64_t hash = UINT64_C(1469598103934665603);
    for (Byte value : data) {
        hash ^= static_cast<std::uint64_t>(value);
        hash *= UINT64_C(1099511628211);
    }
    return hash;
}

std::size_t parse_size(const std::string& text) {
    std::size_t multiplier = 1;
    std::string number = text;
    if (text.size() >= 2) {
        const char suffix = static_cast<char>(
            std::tolower(static_cast<unsigned char>(text[text.size() - 1])));
        if (suffix == 'k' || suffix == 'm' || suffix == 'g') {
            number = text.substr(0, text.size() - 1);
            multiplier = suffix == 'k' ? 1024U
                         : suffix == 'm' ? 1024U * 1024U
                                         : 1024U * 1024U * 1024U;
        } else if (text.size() >= 3 &&
                   std::tolower(static_cast<unsigned char>(
                       text[text.size() - 2])) == 'k' &&
                   text[text.size() - 1] == 'B') {
            number = text.substr(0, text.size() - 2);
            multiplier = 1024U;
        }
    }
    return static_cast<std::size_t>(std::stoull(number) * multiplier);
}

const char* event_name(Event::Type type) {
    switch (type) {
    case Event::Type::StreamStart: return "stream-start";
    case Event::Type::StreamEnd: return "stream-end";
    case Event::Type::ItemStart: return "item-start";
    case Event::Type::ItemEnd: return "item-end";
    case Event::Type::PayloadChunk: return "payload-chunk";
    case Event::Type::LocalTagStart: return "local-tag-start";
    case Event::Type::LocalTagEnd: return "local-tag-end";
    case Event::Type::LocalValueChunk: return "local-value-chunk";
    case Event::Type::Error: return "error";
    case Event::Type::Recovery: return "recovery";
    }
    return "unknown";
}

class PrintingListener : public EventListener {
public:
    bool json = false;
    bool hex_data = false;
    std::uint64_t item_starts = 0;
    std::uint64_t local_tags = 0;
    std::uint64_t payload_bytes = 0;
    std::uint64_t errors = 0;

    void on_event(const Event& event) override {
        if (event.type == Event::Type::ItemStart) {
            ++item_starts;
        } else if (event.type == Event::Type::LocalTagStart) {
            ++local_tags;
        } else if (event.type == Event::Type::PayloadChunk ||
                   event.type == Event::Type::LocalValueChunk) {
            payload_bytes += event.data.size();
        } else if (event.type == Event::Type::Error) {
            ++errors;
        }

        if (json) {
            print_json(event);
        } else {
            print_text(event);
        }
    }

    void print_summary(std::ostream& out, std::uint64_t bytes,
                       double seconds) const {
        const double mib_per_second =
            seconds > 0.0 ? static_cast<double>(bytes) /
                                (1024.0 * 1024.0 * seconds)
                          : 0.0;
        out << "summary bytes=" << bytes << " items=" << item_starts
            << " local_tags=" << local_tags
            << " payload_bytes=" << payload_bytes << " errors=" << errors
            << " elapsed_s=" << std::fixed << std::setprecision(3) << seconds
            << " throughput_mib_s=" << std::setprecision(2)
            << mib_per_second << '\n';
    }

private:
    void print_json(const Event& event) const {
        std::cout << '{'
                  << "\"event\":\"" << event_name(event.type) << '"'
                  << ",\"offset\":" << event.offset
                  << ",\"end_offset\":" << event.end_offset
                  << ",\"length\":" << event.length
                  << ",\"value_offset\":" << event.value_offset
                  << ",\"chunk_index\":" << event.chunk_index
                  << ",\"key\":\"" << key_to_hex(event.key) << '"'
                  << ",\"item\":\"" << item_class_name(event.item) << '"'
                  << ",\"partition\":\"" << partition_kind_name(event.partition)
                  << '"'
                  << ",\"partition_status\":\""
                  << partition_status_name(event.partition_status) << '"'
                  << ",\"length_form\":\""
                  << (event.length_form == LengthForm::Short ? "short"
                      : event.length_form == LengthForm::Long ? "long"
                                                              : "indefinite")
                  << '"'
                  << ",\"length_field_size\":"
                  << static_cast<unsigned>(event.length_field_size)
                  << ",\"local_tag\":" << event.local_tag
                  << ",\"tag_hex\":\"" << tag_hex(event.local_tag) << '"'
                  << ",\"tag_offset\":" << event.tag_offset
                  << ",\"data_size\":" << event.data.size()
                  << ",\"data_fnv1a64\":\""
                  << std::hex << fnv1a64(event.data) << std::dec << '"';

        if (hex_data && !event.data.empty()) {
            std::cout << ",\"data_hex\":\"" << hex_string(event.data) << '"';
        }
        if (event.type == Event::Type::Error) {
            std::cout << ",\"error\":{"
                      << "\"code\":" << static_cast<unsigned>(event.error.code)
                      << ",\"name\":\""
                      << error_code_name(event.error.code) << '"'
                      << ",\"offset\":" << event.error.offset
                      << ",\"detail_offset\":" << event.error.detail_offset
                      << ",\"message\":\""
                      << json_escape(event.error.message) << "\"}";
        }
        std::cout << "}\n";
    }

    void print_text(const Event& event) const {
        std::cout << event_name(event.type) << " offset=" << event.offset;

        switch (event.type) {
        case Event::Type::StreamStart:
            std::cout << '\n';
            break;
        case Event::Type::StreamEnd:
            std::cout << " bytes=" << event.length << '\n';
            break;
        case Event::Type::ItemStart:
            std::cout << " key=" << key_to_hex(event.key)
                      << " class=" << item_class_name(event.item)
                      << " partition=" << partition_kind_name(event.partition)
                      << " status="
                      << partition_status_name(event.partition_status)
                      << " length_form="
                      << (event.length_form == LengthForm::Short ? "short"
                          : event.length_form == LengthForm::Long ? "long"
                                                                  : "indefinite")
                      << " length_field_bytes="
                      << static_cast<unsigned>(event.length_field_size)
                      << " length=" << event.length
                      << " value_offset=" << event.value_offset << '\n';
            break;
        case Event::Type::ItemEnd:
            std::cout << " end=" << event.end_offset
                      << " length=" << event.length
                      << " key=" << key_to_hex(event.key) << '\n';
            break;
        case Event::Type::PayloadChunk:
        case Event::Type::LocalValueChunk:
            std::cout << " length=" << event.data.size()
                      << " chunk_index=" << event.chunk_index
                      << " fnv1a64=0x" << std::hex << fnv1a64(event.data)
                      << std::dec;
            if (event.type == Event::Type::LocalValueChunk) {
                std::cout << " tag=" << tag_hex(event.local_tag)
                          << " tag_offset=" << event.tag_offset;
            }
            std::cout << '\n';
            break;
        case Event::Type::LocalTagStart:
            std::cout << " tag=" << tag_hex(event.local_tag)
                      << " tag_offset=" << event.tag_offset
                      << " length=" << event.length
                      << " value_offset=" << event.value_offset
                      << " length_form="
                      << (event.length_form == LengthForm::Short ? "short"
                          : event.length_form == LengthForm::Long ? "long"
                                                                  : "indefinite")
                      << '\n';
            break;
        case Event::Type::LocalTagEnd:
            std::cout << " tag=" << tag_hex(event.local_tag)
                      << " tag_offset=" << event.tag_offset
                      << " end=" << event.end_offset
                      << " length=" << event.length << '\n';
            break;
        case Event::Type::Error:
            std::cout << " code=" << error_code_name(event.error.code)
                      << " error_offset=" << event.error.offset
                      << " detail_offset=" << event.error.detail_offset
                      << " message=" << event.error.message << '\n';
            break;
        case Event::Type::Recovery:
            std::cout << " key=" << key_to_hex(event.key)
                      << " partition=" << partition_kind_name(event.partition)
                      << " status="
                      << partition_status_name(event.partition_status) << '\n';
            break;
        }
    }
};

void print_usage(std::ostream& out, const char* program) {
    out << "Usage: " << program << " [options] [file]\n"
           "Options:\n"
           "  --json                 Emit JSONL events instead of text.\n"
           "  --hex-data             Include hex bytes for small data events.\n"
           "  --feed-size SIZE       Parser feed chunk size (default 1M).\n"
           "  --block-size SIZE      Canonical payload event block (default 64K).\n"
           "  --no-local             Do not decode local tag/value pairs.\n"
           "  --all-local            Attempt local pairs for every KLV value.\n"
           "  --no-recover           Stop at the first framing error.\n"
           "  -h, --help             Show this help.\n"
           "With no file or '-', read standard input.\n";
}

} // namespace

int main(int argc, char** argv) {
    std::string path;
    PrintingListener listener;
    Config config;
    std::size_t feed_size = 1024U * 1024U;

    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        auto require_value = [&](const std::string& name) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << "missing value for " << name << '\n';
                std::exit(1);
            }
            return argv[++i];
        };

        if (argument == "-h" || argument == "--help") {
            print_usage(std::cout, argv[0]);
            return 0;
        } else if (argument == "--json") {
            listener.json = true;
        } else if (argument == "--hex-data") {
            listener.hex_data = true;
        } else if (argument == "--no-local") {
            config.parse_local_sets = false;
        } else if (argument == "--all-local") {
            config.parse_all_local_sets = true;
        } else if (argument == "--no-recover") {
            config.recover_at_partition = false;
        } else if (argument == "--feed-size") {
            feed_size = parse_size(require_value(argument));
        } else if (argument.rfind("--feed-size=", 0) == 0) {
            feed_size = parse_size(argument.substr(9));
        } else if (argument == "--block-size") {
            config.payload_block_size = parse_size(require_value(argument));
        } else if (argument.rfind("--block-size=", 0) == 0) {
            config.payload_block_size = parse_size(argument.substr(13));
        } else if (argument == "-") {
            path = "-";
        } else if (argument.rfind('-', 0) == 0) {
            std::cerr << "unknown option: " << argument << '\n';
            print_usage(std::cerr, argv[0]);
            return 1;
        } else if (path.empty()) {
            path = argument;
        } else {
            std::cerr << "unexpected positional argument: " << argument << '\n';
            return 1;
        }
    }

    if (feed_size == 0) {
        std::cerr << "feed size must be non-zero\n";
        return 1;
    }

    Parser parser(listener, config);
    std::vector<Byte> buffer(feed_size);
    const auto started = std::chrono::steady_clock::now();

    auto process_stream = [&](auto& input) -> bool {
        while (input) {
            input.read(reinterpret_cast<char*>(buffer.data()),
                       static_cast<std::streamsize>(buffer.size()));
            const std::streamsize count = input.gcount();
            if (count > 0) {
                parser.feed(std::span<const Byte>(
                    buffer.data(), static_cast<std::size_t>(count)));
            }
            if (input.bad()) {
                return false;
            }
        }
        return true;
    };

    bool io_ok = true;
    if (path.empty() || path == "-") {
        io_ok = process_stream(std::cin);
        if (!std::cin.eof() && std::cin.bad()) {
            io_ok = false;
        }
    } else {
        std::ifstream file(path, std::ios::binary);
        if (!file) {
            std::cerr << "cannot open " << path << '\n';
            return 1;
        }
        io_ok = process_stream(file);
    }

    parser.finish();
    const auto finished = std::chrono::steady_clock::now();
    const double seconds =
        std::chrono::duration<double>(finished - started).count();
    listener.print_summary(std::cerr, parser.bytes_fed(), seconds);

    if (!io_ok) {
        std::cerr << "I/O error while reading input\n";
        return 1;
    }
    return listener.errors == 0 ? 0 : 2;
}
