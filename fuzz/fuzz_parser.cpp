#include "step21/parser.hpp"

#include <cstddef>
#include <cstdint>

namespace {

struct CountingSink final : step21::EventSink {
    std::uint64_t entities = 0;
    std::uint64_t diagnostics = 0;
    std::uint64_t bytes = 0;

    void on_entity(step21::Entity&& entity) override {
        ++entities;
        bytes += entity.name.size();
        bytes += entity.parameters.size();
        bytes += entity.parts.size();
    }

    void on_diagnostic(const step21::Diagnostic& diagnostic) override {
        ++diagnostics;
        bytes += diagnostic.message.size();
    }
};

void run(const std::uint8_t* data, std::size_t size, bool split) {
    CountingSink sink;
    step21::Options options;
    options.max_nesting_depth = 32;
    options.max_token_bytes = 64u * 1024u;
    options.max_statement_bytes = 128u * 1024u;
    step21::Parser parser(sink, options);

    if (!split) {
        parser.feed(reinterpret_cast<const char*>(data), size);
    } else {
        std::size_t offset = 0;
        std::size_t selector = 0;
        while (offset < size) {
            const std::size_t width = 1u + ((data[selector % size] + selector) % 17u);
            const std::size_t count = width < size - offset ? width : size - offset;
            parser.feed(reinterpret_cast<const char*>(data + offset), count);
            offset += count;
            ++selector;
        }
    }
    parser.finish();
    (void)sink.entities;
    (void)sink.diagnostics;
    (void)sink.bytes;
}

} // namespace

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    run(data, size, false);
    run(data, size, true);
    return 0;
}
