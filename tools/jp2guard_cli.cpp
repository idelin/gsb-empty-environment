#include "jp2guard/jp2guard.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: jp2guard_cli <file.jp2|file.j2k>\n";
        return 2;
    }

    std::ifstream input(argv[1], std::ios::binary);
    if (!input) {
        std::cerr << "jp2guard: cannot open input file\n";
        return 2;
    }
    std::vector<std::uint8_t> bytes((std::istreambuf_iterator<char>(input)),
                                    std::istreambuf_iterator<char>());
    if (!input.good() && !input.eof()) {
        std::cerr << "jp2guard: failed while reading input file\n";
        return 2;
    }

    const jp2guard::ValidationResult result = jp2guard::validate(bytes);
    if (result.ok()) {
        std::cout << "jp2guard: valid format=" << jp2guard::inputFormatName(result.format)
                  << " boxes=" << result.boxCount
                  << " components=" << result.componentCount
                  << " reference_grid_samples=" << result.referenceGridSamples
                  << " tiles=" << result.tileCount
                  << " tile_parts=" << result.tilePartCount << '\n';
        return 0;
    }

    std::cout << "jp2guard: rejected code=" << jp2guard::errorCodeName(result.code)
              << " offset=" << result.offset
              << " message=\"" << result.message << "\"\n";
    return 1;
}
