#include "dxbc/dxbc_safety.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

void usage(const char* program) {
    std::cerr << "usage: " << program << " <shader.dxbc>\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        usage(argv[0]);
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "cannot open input file: " << argv[1] << '\n';
        return 2;
    }

    std::vector<std::uint8_t> bytes;
    bytes.assign(std::istreambuf_iterator<char>(input),
                 std::istreambuf_iterator<char>());

    const dxbc::Result result = dxbc::check(bytes);
    if (result.ok()) {
        std::cout << "OK\n";
        return 0;
    }

    for (const dxbc::Diagnostic& diagnostic : result.diagnostics) {
        std::cout << "REJECT " << dxbc::to_string(diagnostic.code)
                  << " offset=" << diagnostic.offset
                  << " chunk=" << diagnostic.chunk_index
                  << " message=" << diagnostic.message << '\n';
    }
    return 1;
}
