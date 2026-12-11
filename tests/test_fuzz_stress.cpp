#include "step21/parser.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>

namespace {

struct CountingSink final : step21::EventSink {
    std::uint64_t entities = 0;
    std::uint64_t diagnostics = 0;

    void on_entity(step21::Entity&&) override { ++entities; }
    void on_diagnostic(const step21::Diagnostic&) override { ++diagnostics; }
};

void parse_with_splits(const std::uint8_t* data, std::size_t size, std::uint32_t seed) {
    CountingSink sink;
    step21::Options options;
    options.max_nesting_depth = 24;
    options.max_token_bytes = 32u * 1024u;
    options.max_statement_bytes = 64u * 1024u;
    options.max_values_per_statement = 1024;
    step21::Parser parser(sink, options);
    std::size_t offset = 0;
    while (offset < size) {
        seed = seed * 1664525u + 1013904223u;
        const std::size_t width = 1u + (seed % 23u);
        const std::size_t count = width < size - offset ? width : size - offset;
        parser.feed(reinterpret_cast<const char*>(data + offset), count);
        offset += count;
    }
    parser.finish();
}

} // namespace

int main() {
    std::uint32_t state = 0x12345678u;
    std::string input;
    for (int iteration = 0; iteration < 20000; ++iteration) {
        state = state * 1664525u + 1013904223u;
        const std::size_t size = static_cast<std::size_t>(state % 512u);
        input.resize(size);
        for (std::size_t i = 0; i < size; ++i) {
            state = state * 1664525u + 1013904223u;
            input[i] = static_cast<char>(state >> 24u);
        }
        parse_with_splits(reinterpret_cast<const std::uint8_t*>(input.data()), input.size(), state);
    }
    std::cout << "fuzz stress completed\n";
    return EXIT_SUCCESS;
}
