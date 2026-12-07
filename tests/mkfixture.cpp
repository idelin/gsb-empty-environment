// mkfixture.cpp - write a built-in scenario image to a file for CLI/CTest use.
//
// Usage: advfs_mkfixture <good|bad|cycle|bsmrt|xor|contradiction|alias|...> <out.img>

#include "advfs_image_builder.hpp"

#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

using namespace advfs::test;

namespace {

std::vector<std::uint8_t> buildScenario(const std::string& name) {
    if (name == "good") return buildGoodImage();
    if (name == "types") return buildAllRecordTypesImage();
    if (name == "cycle") return buildCycleImage();
    if (name == "self") return buildSelfReferenceImage();
    if (name == "mcid-range") return buildMcidRangeImage();
    if (name == "bsmrt") return buildBsmrtFaultImage();
    if (name == "monotonic-bad") return buildMonotonicBadImage();
    if (name == "monotonic-good") return buildMonotonicGoodImage();
    if (name == "wrap") return buildWrapImage();
    if (name == "out-volume") return buildOutOfVolumeImage();
    if (name == "xor") return buildSbmXorImage();
    if (name == "xor-checkword") return buildSbmCheckWordImage();
    if (name == "contradiction") return buildSbmContradictionImage();
    if (name == "alias") return buildBlockAliasImage();
    if (name == "bad" || name == "kitchen-sink") return buildKitchenSinkImage();
    throw std::runtime_error("unknown scenario: " + name);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        std::cerr << "usage: " << (argc > 0 ? argv[0] : "advfs_mkfixture")
                  << " <scenario> <output.img>\n";
        std::cerr << "scenarios: good types cycle self mcid-range bsmrt "
                     "monotonic-bad monotonic-good wrap out-volume xor "
                     "xor-checkword contradiction alias bad\n";
        return 2;
    }

    const std::string scenario = argv[1];
    const std::string output = argv[2];

    std::vector<std::uint8_t> image;
    try {
        image = buildScenario(scenario);
    } catch (const std::exception& ex) {
        std::cerr << "mkfixture: " << ex.what() << "\n";
        return 2;
    }

    std::ofstream file(output, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "mkfixture: cannot open output '" << output << "'\n";
        return 3;
    }
    file.write(reinterpret_cast<const char*>(image.data()),
              static_cast<std::streamsize>(image.size()));
    file.close();
    if (!file) {
        std::cerr << "mkfixture: write failed for '" << output << "'\n";
        return 4;
    }
    std::cout << "wrote scenario '" << scenario << "' (" << image.size()
              << " bytes) to " << output << "\n";
    return 0;
}
