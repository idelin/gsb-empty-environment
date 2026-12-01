// Generates synthetic on-disk Btrfs images for manual testing and for the
// btrfs-approve CLI. Kinds mirror the unit-test scenarios.
//
// Usage: btrfs-fixture <kind> <output-path>
//   compliant-crc | compliant-sha | cycle | shared
//   leaf-overlap | leaf-header | leaf-oob
//   chunk-phys-oob | chunk-overflow | chunk-overlap

#include "btrfs_fixture.hpp"

#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool writeImageFile(const std::string& path,
                    const std::vector<std::uint8_t>& data) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }
    output.write(reinterpret_cast<const char*>(data.data()),
                 static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(output);
}

void printKinds(std::ostream& output, const char* program) {
    output << "Usage: " << program
           << " <compliant-crc|compliant-sha|cycle|shared|leaf-overlap|"
              "leaf-header|leaf-oob|chunk-phys-oob|chunk-overflow|"
              "chunk-overlap> <output>\n";
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        printKinds(std::cerr, argv[0]);
        return 2;
    }

    const std::string kind = argv[1];
    const std::string output_path = argv[2];
    std::vector<std::uint8_t> image;

    using namespace btrfs_guard::fixture;
    if (kind == "compliant-crc") {
        image = buildCompliant(0);
    } else if (kind == "compliant-sha") {
        image = buildCompliant(2);
    } else if (kind == "cycle") {
        image = buildCycle();
    } else if (kind == "shared") {
        image = buildSharedChild();
    } else if (kind == "leaf-overlap") {
        image = buildLeafAttack(LeafAttack::Overlap);
    } else if (kind == "leaf-header") {
        image = buildLeafAttack(LeafAttack::HeaderIntrusion);
    } else if (kind == "leaf-oob") {
        image = buildLeafAttack(LeafAttack::OutOfBounds);
    } else if (kind == "chunk-phys-oob") {
        image = buildChunkAttack("physical-oob");
    } else if (kind == "chunk-overflow") {
        image = buildChunkAttack("logical-overflow");
    } else if (kind == "chunk-overlap") {
        image = buildChunkAttack("logical-overlap");
    } else {
        std::cerr << "btrfs-fixture: unknown kind '" << kind << "'\n";
        printKinds(std::cerr, argv[0]);
        return 2;
    }

    if (!writeImageFile(output_path, image)) {
        std::cerr << "btrfs-fixture: cannot write '" << output_path << "'\n";
        return 2;
    }
    std::cout << "wrote " << image.size() << " bytes (" << kind << ") to "
              << output_path << '\n';
    return 0;
}
