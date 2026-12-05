// Generates the built-in normal and attack sample images into a directory.
// Used by CTest to exercise the CLI end-to-end.

#include "sample_scenarios.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool write_sample(const std::filesystem::path& directory, const std::string& name,
                  const std::vector<std::uint8_t>& image) {
    const std::filesystem::path path = directory / name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "failed to open " << path << "\n";
        return false;
    }
    file.write(reinterpret_cast<const char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
    if (!file) {
        std::cerr << "failed to write " << path << "\n";
        return false;
    }
    std::cout << "wrote " << path << " (" << image.size() << " bytes)\n";
    return true;
}

}  // namespace

int main(int argc, char** argv) {
    const std::filesystem::path directory =
        argc > 1 ? std::filesystem::path(argv[1]) : std::filesystem::path("samples");
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) {
        std::cerr << "cannot create sample directory " << directory << ": " << error.message()
                  << "\n";
        return 2;
    }

    const bool ok =
        write_sample(directory, "normal.iso", iso9660test::make_normal_image()) &&
        write_sample(directory, "reloc_benign.iso", iso9660test::make_reloc_benign_image()) &&
        write_sample(directory, "ce_cycle.iso", iso9660test::make_ce_cycle_image()) &&
        write_sample(directory, "ce_oob.iso", iso9660test::make_ce_oob_image()) &&
        write_sample(directory, "cl_loop.iso", iso9660test::make_cl_loop_image()) &&
        write_sample(directory, "pl_loop.iso", iso9660test::make_pl_loop_image()) &&
        write_sample(directory, "overlap.iso", iso9660test::make_overlap_image()) &&
        write_sample(directory, "nm_attacks.iso", iso9660test::make_nm_attacks_image()) &&
        write_sample(directory, "sl_escape.iso", iso9660test::make_sl_escape_image()) &&
        write_sample(directory, "sl_nul.iso", iso9660test::make_sl_nul_image()) &&
        write_sample(directory, "sl_component_oob.iso",
                     iso9660test::make_sl_component_oob_image()) &&
        write_sample(directory, "endian_disguise.iso",
                     iso9660test::make_endian_disguise_image()) &&
        write_sample(directory, "integer_overflow.iso",
                     iso9660test::make_integer_overflow_image());
    return ok ? 0 : 1;
}
