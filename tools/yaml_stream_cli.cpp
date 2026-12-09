#include "yaml_stream.hpp"

#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace {

void print_escaped(std::string_view value) {
    for (unsigned char c : value) {
        switch (c) {
            case '\n': std::fputs("\\n", stdout); break;
            case '\r': std::fputs("\\r", stdout); break;
            case '\t': std::fputs("\\t", stdout); break;
            case '\\': std::fputs("\\\\", stdout); break;
            default:
                if (c < 0x20) std::printf("\\x%02X", c);
                else std::putchar(static_cast<int>(c));
        }
    }
}

const char* event_name(yamlstream::EventType type) {
    switch (type) {
        case yamlstream::EventType::DocumentStart: return "document-start";
        case yamlstream::EventType::DocumentEnd: return "document-end";
        case yamlstream::EventType::MappingStart: return "mapping-start";
        case yamlstream::EventType::MappingEnd: return "mapping-end";
        case yamlstream::EventType::SequenceStart: return "sequence-start";
        case yamlstream::EventType::SequenceEnd: return "sequence-end";
        case yamlstream::EventType::Scalar: return "scalar";
        case yamlstream::EventType::Alias: return "alias";
    }
    return "unknown";
}

} // namespace

int main(int argc, char** argv) {
    FILE* input = stdin;
    if (argc > 1) {
        input = std::fopen(argv[1], "rb");
        if (!input) {
            std::fprintf(stderr, "cannot open %s\n", argv[1]);
            return 2;
        }
    }

    yamlstream::Parser parser([](const yamlstream::Event& event) {
        const auto& begin = event.span.begin;
        const auto& end = event.span.end;
        std::printf("%s offset=%llu-%llu line=%u:%u end=%u:%u style=%u",
                    event_name(event.type),
                    static_cast<unsigned long long>(begin.offset),
                    static_cast<unsigned long long>(end.offset), begin.line,
                    begin.column, end.line, end.column,
                    static_cast<unsigned>(event.style));
        if (!event.anchor.empty()) {
            std::printf(" anchor=");
            print_escaped(event.anchor);
        }
        if (!event.tag.empty()) {
            std::printf(" tag=");
            print_escaped(event.tag);
        }
        if (event.type == yamlstream::EventType::Scalar ||
            event.type == yamlstream::EventType::Alias) {
            std::printf(" value=");
            print_escaped(event.value);
        }
        std::putchar('\n');
    });

    char buffer[16 * 1024];
    std::size_t count = 0;
    while ((count = std::fread(buffer, 1, sizeof(buffer), input)) > 0) {
        if (!parser.feed(std::string_view(buffer, count))) {
            const auto& error = parser.error();
            std::fprintf(stderr, "%s at offset=%llu line=%u column=%u: %s\n",
                         yamlstream::error_code_name(error.code),
                         static_cast<unsigned long long>(error.at.offset),
                         error.at.line, error.at.column, error.message.c_str());
            if (input != stdin) std::fclose(input);
            return 1;
        }
    }
    if (std::ferror(input)) {
        std::fprintf(stderr, "input read error\n");
        if (input != stdin) std::fclose(input);
        return 2;
    }
    if (!parser.finish()) {
        const auto& error = parser.error();
        std::fprintf(stderr, "%s at offset=%llu line=%u column=%u: %s\n",
                     yamlstream::error_code_name(error.code),
                     static_cast<unsigned long long>(error.at.offset),
                     error.at.line, error.at.column, error.message.c_str());
        if (input != stdin) std::fclose(input);
        return 1;
    }
    if (input != stdin) std::fclose(input);
    return 0;
}
