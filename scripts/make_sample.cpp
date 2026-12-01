// Development utility: generates three raw MPLS-over-GRE sample packets into
// the paths given as argv[1..3] (golden compliant, Router Alert label 1,
// keyless structural). It reuses the test packet builder and links libmpgre.
// Not part of the shipped library or test suite.
//
//   clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror \
//     -Iinclude -Itests scripts/make_sample.cpp build-make/libmpgre.a \
//     -o "$TMPDIR/make_sample"

#include "test_helpers.hpp"

#include <fstream>
#include <vector>

using namespace mpgre_test;

namespace {

void writeFile(const char* path, const std::vector<std::uint8_t>& data) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(data.data()),
                 static_cast<std::streamsize>(data.size()));
}

} // namespace

int main(int argc, char** argv) {
    if (argc < 4) {
        return 2;
    }

    writeFile(argv[1], buildPacket(goldenSpec()));

    PacketSpec routerAlert = goldenSpec();
    routerAlert.labels = {LabelSpec{1U, 0U, 64U, true}};
    writeFile(argv[2], buildPacket(routerAlert));

    PacketSpec keyless = goldenSpec();
    keyless.gre.kPresent = false;
    keyless.gre.sPresent = false;
    writeFile(argv[3], buildPacket(keyless));

    return 0;
}
