// Development utility: emit deterministic SOM fixture samples into a directory
// (default ./samples) for manual CLI/gateway checks. It reuses the same
// canonical builder as the test suite and never executes the images.
//
// Build (from the repository root):
//   clang++ -std=c++17 -Iinclude -Isrc -Itests tools/make_samples.cpp \
//       -o "$TMPDIR/make_samples" && "$TMPDIR/make_samples" samples

#include "som_fixture.hpp"

#include <fstream>
#include <iostream>
#include <string>

using namespace somgate_test;
using namespace somgate::layout;

namespace {

void write_file(const std::string& path,
                const std::vector<std::uint8_t>& image) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::cerr << "cannot write " << path << "\n";
        std::exit(1);
    }
    out.write(reinterpret_cast<const char*>(image.data()),
               static_cast<std::streamsize>(image.size()));
}

} // namespace

int main(int argc, char** argv) {
    const std::string dir = argc > 1 ? argv[1] : "samples";

    write_file(dir + "/valid_exec.som", build_fixture().image);

    Fixture subspace_overlap = build_fixture();
    put_be32(subspace_overlap.image,
             subspace_overlap.layout.subspaces +
                 1 * SUBSPACE_RECORD_SIZE + SS_START,
             0x1080u);
    write_file(dir + "/attack_subspace_overlap.som",
               subspace_overlap.image);

    BuildConfig overlap_config;
    overlap_config.overlapping_space_slices = true;
    write_file(dir + "/attack_space_slice_overlap.som",
               build_fixture(overlap_config).image);

    Fixture string_index = build_fixture();
    put_be32(string_index.image,
             string_index.layout.symbols + SYM_NAME, 0xFFFFFF00u);
    write_file(dir + "/attack_string_index.som", string_index.image);

    Fixture reloc_oob = build_fixture();
    put_be32(reloc_oob.image,
             reloc_oob.layout.fixups + FX_SUBSPACE_OFFSET, 0xFFFFu);
    write_file(dir + "/attack_reloc_target_oob.som", reloc_oob.image);

    Fixture reloc_symbol = build_fixture();
    put_be32(reloc_symbol.image,
             reloc_symbol.layout.fixups + FX_SYMBOL_ONE, 0x0100u);
    write_file(dir + "/attack_reloc_symbol_oob.som", reloc_symbol.image);

    Fixture dimension_wrap = build_fixture();
    put_be32(dimension_wrap.image, HDR_SPACE_TOTAL, 0x80000000u);
    write_file(dir + "/attack_dimension_wrap.som", dimension_wrap.image);

    Fixture region_overlap = build_fixture();
    put_be32(region_overlap.image, HDR_SYMBOL_LOC,
             static_cast<std::uint32_t>(region_overlap.layout.spaces));
    write_file(dir + "/attack_region_overlap.som", region_overlap.image);

    // A real fixture cut just after the 116-byte header: every table pointer
    // now points past EOF, so table range audits must reject it.
    Fixture truncated_fixture = build_fixture();
    truncated_fixture.image.resize(HEADER_SIZE_FULL + 4);
    write_file(dir + "/attack_truncated.som", truncated_fixture.image);

    std::cout << "wrote 10 SOM samples to " << dir << "\n";
    return 0;
}
