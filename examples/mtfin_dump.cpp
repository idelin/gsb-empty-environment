#include "mtfin/parser.hpp"

#include <cstddef>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>

namespace {

void write_json_string(std::string_view value) {
    std::cout << '"';
    for (unsigned char byte : value) {
        switch (byte) {
            case '"':
                std::cout << "\\\"";
                break;
            case '\\':
                std::cout << "\\\\";
                break;
            case '\n':
                std::cout << "\\n";
                break;
            case '\r':
                std::cout << "\\r";
                break;
            case '\t':
                std::cout << "\\t";
                break;
            default:
                if (byte < 0x20) {
                    static constexpr char hex[] = "0123456789abcdef";
                    std::cout << "\\u00" << hex[byte >> 4] << hex[byte & 0x0f];
                } else {
                    std::cout << static_cast<char>(byte);
                }
                break;
        }
    }
    std::cout << '"';
}

class JsonHandler final : public mtfin::Handler {
public:
    void on_event(const mtfin::Event& event) override {
        std::cout << "{\"event\":";
        write_json_string(mtfin::to_string(event.kind));
        std::cout << ",\"offset\":" << event.offset;
        if (event.block != mtfin::Block::none) {
            std::cout << ",\"block\":" << mtfin::to_string(event.block);
        }
        if (event.error != mtfin::ErrorCode::none) {
            std::cout << ",\"error\":";
            write_json_string(mtfin::to_string(event.error));
        }
        if (event.kind == mtfin::EventKind::message_end ||
            event.kind == mtfin::EventKind::stream_end) {
            std::cout << ",\"status\":";
            write_json_string(
                event.kind == mtfin::EventKind::stream_end
                    ? mtfin::to_string(event.stream_status)
                    : mtfin::to_string(event.message_status));
        }
        if (!event.tag.empty()) {
            std::cout << ",\"tag\":";
            write_json_string(event.tag);
        }
        if (!event.qualifier.empty()) {
            std::cout << ",\"qualifier\":";
            write_json_string(event.qualifier);
        }
        if (!event.value.empty()) {
            std::cout << ",\"value\":";
            write_json_string(event.value);
        }
        if (!event.checksum.empty()) {
            std::cout << ",\"checksum\":";
            write_json_string(event.checksum);
        }
        if (!event.subfields.empty()) {
            std::cout << ",\"subfields\":[";
            for (std::size_t index = 0; index < event.subfields.size(); ++index) {
                if (index != 0) {
                    std::cout << ',';
                }
                write_json_string(event.subfields[index]);
            }
            std::cout << ']';
        }
        std::cout << "}\n";
    }
};

}  // namespace

int main(int argc, char** argv) {
    std::ios::sync_with_stdio(false);

    std::ifstream file;
    std::istream* input = &std::cin;
    if (argc > 1) {
        file.open(argv[1], std::ios::binary);
        if (!file) {
            std::cerr << "cannot open " << argv[1] << '\n';
            return 1;
        }
        input = &file;
    }

    JsonHandler handler;
    mtfin::Parser parser(handler);
    std::string buffer(64U * 1024U, '\0');
    while (input->good()) {
        input->read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        const std::streamsize count = input->gcount();
        if (count > 0) {
            parser.feed(std::string_view(
                buffer.data(), static_cast<std::size_t>(count)));
        }
    }
    parser.finish();
    return 0;
}
