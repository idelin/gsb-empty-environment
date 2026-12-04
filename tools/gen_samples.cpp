// Generate the canonical legal / attack Annex-B sample streams into a
// directory (default: ./samples). Used for manual CLI verification and as
// reproducible fixtures.

#include "scenarios.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

namespace {

struct Sample {
    const char* fileName;
    std::vector<std::uint8_t> (*build)();
};

void writeSample(const fs::path& directory, const Sample& sample) {
    const std::vector<std::uint8_t> data = sample.build();
    const fs::path path = directory / sample.fileName;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "failed to write " << path << '\n';
        std::exit(2);
    }
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    std::cout << path.string() << " (" << data.size() << " bytes)\n";
}

}  // namespace

int main(int argc, char** argv) {
    const fs::path directory =
        argc > 1 ? fs::path(argv[1]) : fs::path("samples");
    std::error_code ec;
    fs::create_directories(directory, ec);
    if (ec) {
        std::cerr << "failed to create directory " << directory << ": "
                  << ec.message() << '\n';
        return 2;
    }

    const Sample samples[] = {
        {"01_legal_sps_pps_idr.h265", hgscenario::legalStream},
        {"02_ue_overflow.h265", hgscenario::ueOverflowStream},
        {"03_illegal_emulation_prevention.h265",
         hgscenario::illegalEmulationPreventionStream},
        {"04_bare_start_code_in_rbsp.h265",
         hgscenario::bareStartCodeInRbspStream},
        {"05_too_many_st_ref_pic_sets.h265",
         hgscenario::tooManyShortTermRefPicSetsStream},
        {"06_rps_count_exceeds_dpb.h265",
         hgscenario::rpsCountExceedsDpbStream},
        {"07_tile_overflow.h265", hgscenario::tileOverflowStream},
        {"08_tile_count_overflow.h265", hgscenario::tileCountOverflowStream},
        {"09_dangling_sps_reference.h265",
         hgscenario::danglingSpsReferenceStream},
        {"10_dangling_pps_reference.h265",
         hgscenario::danglingPpsReferenceStream},
        {"11_slice_address_overflow.h265",
         hgscenario::sliceAddressOverflowStream},
        {"12_invalid_ref_rps_idx.h265", hgscenario::invalidRefRpsIdxStream},
        {"13_scaling_bad_matrix_index.h265",
         hgscenario::scalingBadMatrixStream},
        {"14_scaling_bad_coefficient.h265",
         hgscenario::scalingBadCoefficientStream},
        {"15_scaling_valid.h265", hgscenario::scalingValidStream},
        {"16_invalid_init_qp.h265", hgscenario::invalidInitQpStream},
    };
    for (const Sample& sample : samples) {
        writeSample(directory, sample);
    }
    std::cout << "generated " << sizeof(samples) / sizeof(samples[0])
              << " sample streams in " << directory.string() << '\n';
    return 0;
}
