#include "wasm_stream/wasm_stream_parser.hpp"

#include <array>
#include <fstream>
#include <iostream>
#include <string>
#include <string_view>
#include <vector>

namespace {

const char* kind_name(wasm_stream::EventKind kind) {
    using wasm_stream::EventKind;
    switch (kind) {
        case EventKind::ModuleHeader: return "module-header";
        case EventKind::SectionHeader: return "section-header";
        case EventKind::CustomName: return "custom-name";
        case EventKind::SectionCount: return "section-count";
        case EventKind::Entry: return "entry";
        case EventKind::SectionEnd: return "section-end";
        case EventKind::StreamEnd: return "stream-end";
    }
    return "unknown";
}

void print_event(const wasm_stream::Event& event) {
    std::cout << event.sequence << ' ' << kind_name(event.kind)
              << " section=" << static_cast<int>(event.section_id)
              << " index=" << event.index
              << " range=[" << event.offset << ',' << event.end_offset << ')';
    if (event.kind == wasm_stream::EventKind::SectionHeader ||
        event.kind == wasm_stream::EventKind::SectionEnd) {
        std::cout << " id=" << static_cast<int>(event.section.id)
                  << " size=" << event.section.declared_size
                  << " payload=[" << event.section.payload_offset << ','
                  << event.section.end_offset << ')';
    }
    if (!event.name.empty()) {
        std::cout << " name=" << event.name;
    }
    if (event.kind == wasm_stream::EventKind::Entry) {
        std::cout << " entry-range=[" << event.entry.start_offset << ','
                  << event.entry.end_offset << ')';
        if (event.entry.value != 0 || event.kind == wasm_stream::EventKind::Entry) {
            std::cout << " value=" << event.entry.value;
        }
        if (!event.entry.indices.empty()) {
            std::cout << " indices=";
            for (std::size_t i = 0; i < event.entry.indices.size(); ++i) {
                if (i) std::cout << ',';
                std::cout << event.entry.indices[i];
            }
        }
        if (!event.entry.type.parameters.empty() || !event.entry.type.results.empty()) {
            std::cout << " types=p[";
            for (std::uint8_t type : event.entry.type.parameters) std::cout << static_cast<int>(type) << ',';
            std::cout << "]r[";
            for (std::uint8_t type : event.entry.type.results) std::cout << static_cast<int>(type) << ',';
            std::cout << ']';
        }
    }
    std::cout << '\n';
}

int run_file(const std::string& path, std::size_t chunk_size) {
    std::ifstream file;
    std::istream* input = &std::cin;
    if (path != "-") {
        file.open(path, std::ios::binary);
        if (!file) {
            std::cerr << "cannot open input: " << path << '\n';
            return 2;
        }
        input = &file;
    }

    wasm_stream::WasmStreamParser parser;
    std::array<std::uint8_t, 4096> buffer{};
    while (*input) {
        input->read(reinterpret_cast<char*>(buffer.data()),
                    static_cast<std::streamsize>(chunk_size < buffer.size() ? chunk_size : buffer.size()));
        const std::streamsize read_count = input->gcount();
        if (read_count <= 0) break;
        auto result = parser.feed(buffer.data(), static_cast<std::size_t>(read_count));
        for (const wasm_stream::Event& event : result.events) print_event(event);
        if (result.error.has_value()) {
            std::cerr << "error=" << wasm_stream::error_code_name(result.error->code)
                      << " offset=" << result.error->offset
                      << " end=" << result.error->end_offset
                      << " message=" << result.error->message << '\n';
            return 1;
        }
    }

    auto finished = parser.finish();
    for (const wasm_stream::Event& event : finished.events) print_event(event);
    if (finished.error.has_value()) {
        std::cerr << "error=" << wasm_stream::error_code_name(finished.error->code)
                  << " offset=" << finished.error->offset
                  << " end=" << finished.error->end_offset
                  << " message=" << finished.error->message << '\n';
        return 1;
    }
    std::cerr << "ok bytes=" << parser.bytes_seen() << '\n';
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    std::size_t chunk_size = 4096;
    for (int i = 1; i < argc; ++i) {
        std::string argument = argv[i];
        if (argument == "--chunk" && i + 1 < argc) {
            chunk_size = static_cast<std::size_t>(std::stoull(argv[++i]));
            if (chunk_size == 0) {
                std::cerr << "--chunk must be positive\n";
                return 2;
            }
        } else if (argument.rfind("--chunk=", 0) == 0) {
            chunk_size = static_cast<std::size_t>(std::stoull(argument.substr(8)));
        } else if (argument == "--help" || argument == "-h") {
            std::cout << "usage: wasm_stream_dump [--chunk N] <wasm-file|->\n";
            return 0;
        } else if (path.empty()) {
            path = argument;
        } else {
            std::cerr << "unexpected argument: " << argument << '\n';
            return 2;
        }
    }
    if (path.empty()) {
        std::cerr << "usage: wasm_stream_dump [--chunk N] <wasm-file|->\n";
        return 2;
    }
    return run_file(path, chunk_size);
}
