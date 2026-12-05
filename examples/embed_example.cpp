// embed_example.cpp - Minimal example of embedding bfsdetect in an admission
// gateway: read an image, scan the buffer, and admit only when clean.
#include "bfsdetect/bfs_detect.hpp"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <vector>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: embed_example <bfs-image>\n";
        return 2;
    }

    std::ifstream file(argv[1], std::ios::binary);
    if (!file) {
        std::cerr << "embed_example: cannot open '" << argv[1] << "'\n";
        return 2;
    }
    std::vector<std::uint8_t> image(
        (std::istreambuf_iterator<char>(file)),
        std::istreambuf_iterator<char>());

    const bfsdetect::Report report = bfsdetect::scanImage(image);
    std::cout << report.text();

    // Gateway policy: any classification finding blocks mounting.
    return report.clean() ? 0 : 1;
}
