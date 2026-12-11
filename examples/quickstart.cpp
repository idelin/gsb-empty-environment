#include "bufr_stream/bufr.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

std::vector<std::uint8_t> read_file(const std::string& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) return {};
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input),
                                     std::istreambuf_iterator<char>());
}

} // namespace

int main(int argc, char** argv) {
    bufr::TableRegistry tables;

    if (argc < 2) {
        const bufr::DecodeResult result = bufr::decode_all({}, tables);
        std::cout << "empty stream status=" << static_cast<int>(result.report.status) << '\n';
        return 0;
    }

    const std::vector<std::uint8_t> data = read_file(argv[1]);
    const std::span<const std::byte> view(
        reinterpret_cast<const std::byte*>(data.data()), data.size());
    const bufr::DecodeResult result = bufr::decode_all(view, tables);

    std::cout << "messages=" << result.report.messages
              << " zero_subset=" << result.report.zero_subset_messages
              << " errors=" << result.report.error_count
              << " status=" << static_cast<int>(result.report.status) << '\n';
    for (const bufr::DecodeError& error : result.errors) {
        std::cerr << bufr::error_code_name(error.code) << " at byte offset "
                  << error.offset << ": " << error.message << '\n';
    }
    return result.errors.empty() ? 0 : 2;
}
