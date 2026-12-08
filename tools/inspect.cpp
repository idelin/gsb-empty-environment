#include "../tests/gguf_support.hpp"

#include <fstream>
#include <iostream>
#include <iterator>

using namespace gguf_stream_test;

namespace {

InputBytes read_file(const char* path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    const std::istreambuf_iterator<char> begin(file);
    const std::istreambuf_iterator<char> end;
    const std::vector<char> characters(begin, end);
    InputBytes input;
    input.reserve(characters.size());
    for (char value : characters) {
        input.push_back(static_cast<std::byte>(static_cast<uint8_t>(value)));
    }
    return input;
}

int inspect_input(const InputBytes& input, const gguf_stream::Config& config) {
    Recorder recorder;
    gguf_stream::Parser parser(config, recorder, &recorder);

    std::cout << "input bytes=" << input.size() << " first=" << hex(
        std::span<const std::byte>{input.data(), std::min<size_t>(input.size(), 16)})
              << '\n';

    gguf_stream::Status status = parser.feed(input);
    std::cout << "feed status=" << static_cast<int>(status) << '\n';
    gguf_stream::Status finish = parser.finish();
    std::cout << "finish status=" << static_cast<int>(finish) << '\n';
    if (parser.error().code != gguf_stream::ErrorCode::None) {
        std::cout << "error code=" << static_cast<int>(parser.error().code)
                  << " offset=" << parser.error().offset
                  << " message=" << (parser.error().message ? parser.error().message : "")
                  << '\n';
    }
    for (const std::string& event : recorder.events) {
        std::cout << event << '\n';
    }
    return parser.error().code == gguf_stream::ErrorCode::None ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
    gguf_stream::Config config;
    if (argc >= 2) {
        InputBytes input = read_file(argv[1]);
        if (input.empty()) {
            std::cerr << "cannot read non-empty input: " << argv[1] << '\n';
            return 2;
        }
        return inspect_input(input, config);
    }

    BinaryWriter writer;
    writer.u32(gguf_stream::kGgufMagic);
    writer.u32(3);
    writer.u64(0);
    writer.u64(0);
    InputBytes minimal = std::move(writer.data);
    return inspect_input(minimal, config);
}
