// Generates deterministic FITS fixtures (valid + attack samples) into the
// directory given as argv[1]. Used by CTest to exercise the file API and
// the fits_check CLI end to end.

#include "fits_builder.hpp"

#include <filesystem>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool writeFile(const std::string& path, const std::vector<std::uint8_t>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output.is_open()) {
        std::cerr << "cannot write " << path << "\n";
        return false;
    }
    output.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    return static_cast<bool>(output);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "usage: fits_gen_fixtures <output-directory>\n";
        return 2;
    }
    const std::string directory = argv[1];
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        std::cerr << "cannot create fixture directory " << directory << ": "
                  << error.message() << "\n";
        return 1;
    }

    struct Fixture {
        const char* name;
        std::vector<std::uint8_t> bytes;
    };
    std::vector<Fixture> fixtures = {
        {"valid_multi.fits", fits_test::buildValidMulti()},
        {"overflow.fits", fits_test::buildOverflowFixture()},
        {"duplicate.fits", fits_test::buildDuplicateFixture()},
        {"truncated.fits", fits_test::buildTruncatedFixture()},
        {"heap_oob.fits", fits_test::buildHeapOobFixture()},
        {"heap_negative.fits", [&] {
             fits_test::BintableTamper tamper;
             tamper.overrideRow0POffset = true;
             tamper.row0POffset = 0xFFFFFFFFu;
             return fits_test::prependPrimary(
                 fits_test::buildBintableHdu(tamper));
         }()},
    };

    for (const Fixture& fixture : fixtures) {
        std::string path = directory + "/" + fixture.name;
        if (!writeFile(path, fixture.bytes)) {
            return 1;
        }
        std::cout << "wrote " << path << " (" << fixture.bytes.size()
                  << " bytes)\n";
    }
    return 0;
}
