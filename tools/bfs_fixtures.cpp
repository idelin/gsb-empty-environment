// bfs_fixtures.cpp - Write the built-in valid + malicious BFS images to a
// directory for manual gateway/CLI verification.
//
// Usage: bfs_fixtures [output-dir]   (default: ./bfs_fixtures)
#include "bfs_image_builder.hpp"

#include <cstdio>
#include <string>

int main(int argc, char** argv) {
    std::string dir = (argc > 1) ? argv[1] : "bfs_fixtures";
    const int written = bfsfixture::writeFixtures(dir);
    if (written <= 0) {
        std::fprintf(stderr, "bfs_fixtures: failed to write fixtures into '%s'\n",
                     dir.c_str());
        return 1;
    }
    std::printf("bfs_fixtures: wrote %d image(s) to %s/\n", written, dir.c_str());
    std::printf("Scan the known-good image with: bfs_scan %s/%s (expect exit 0)\n",
                dir.c_str(), bfsfixture::validFileName());
    return 0;
}
