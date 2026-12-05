// Writes the generated valid and malicious HEIF fixtures to a directory so
// the CLI and external tooling can exercise the library on real files.

#include "heif_sample_factory.hpp"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

using Generator = std::vector<std::uint8_t> (*)();

struct Fixture {
  const char* filename;
  Generator generate;
  bool expect_admitted;
};

int main(int argc, char** argv) {
  if (argc != 2) {
    std::cerr << "Usage: " << argv[0] << " <output-directory>\n";
    return 2;
  }
  const fs::path output_dir = argv[1];
  std::error_code error;
  fs::create_directories(output_dir, error);
  if (error) {
    std::cerr << "cannot create output directory " << output_dir << ": "
              << error.message() << "\n";
    return 2;
  }

  const std::vector<Fixture> fixtures = {
      {"valid_single.heif", heif_guard_fixtures::valid_single, true},
      {"valid_grid_2x2.heif", heif_guard_fixtures::valid_grid_2x2, true},
      {"valid_single_idat.heif",
       heif_guard_fixtures::valid_single_idat_method1, true},
      {"unknown_brand.heif", heif_guard_fixtures::sample_unknown_brand, true},
      {"mal_box_size_small.heif",
       heif_guard_fixtures::mal_box_size_too_small, false},
      {"mal_box_end_beyond_file.heif",
       heif_guard_fixtures::mal_box_end_beyond_file, false},
      {"mal_large_wrap.heif", heif_guard_fixtures::mal_large_size_wrap, false},
      {"mal_child_out_of_parent.heif",
       heif_guard_fixtures::mal_child_out_of_parent, false},
      {"mal_iloc_bad_width.heif",
       heif_guard_fixtures::mal_iloc_bad_field_width, false},
      {"mal_iloc_extent_overflow.heif",
       heif_guard_fixtures::mal_iloc_extent_overflow, false},
      {"mal_iloc_out_of_file.heif",
       heif_guard_fixtures::mal_iloc_out_of_file, false},
      {"mal_iloc_overlap_meta.heif",
       heif_guard_fixtures::mal_iloc_overlaps_meta, false},
      {"mal_iloc_idat_oob.heif",
       heif_guard_fixtures::mal_iloc_idat_out_of_bounds, false},
      {"mal_iref_missing_target.heif",
       heif_guard_fixtures::mal_iref_missing_target, false},
      {"mal_iref_self_cycle.heif",
       heif_guard_fixtures::mal_iref_self_reference, false},
      {"mal_iref_cycle.heif", heif_guard_fixtures::mal_iref_cycle, false},
      {"mal_iref_depth.heif", heif_guard_fixtures::mal_iref_depth, false},
      {"mal_grid_count_mismatch.heif",
       heif_guard_fixtures::mal_grid_tile_count_mismatch, false},
      {"mal_grid_pixel_bomb.heif",
       heif_guard_fixtures::mal_grid_pixel_bomb, false},
      {"mal_ispe_pixel_bomb.heif",
       heif_guard_fixtures::mal_ispe_pixel_bomb, false},
      {"mal_ipma_index_oob.heif",
       []() { return heif_guard_fixtures::mal_ipma_index_out_of_range(); },
       false},
      {"mal_pitm_missing.heif", heif_guard_fixtures::mal_pitm_missing, false},
      {"mal_pitm_id_missing.heif",
       heif_guard_fixtures::mal_pitm_id_not_found, false},
  };

  int failed = 0;
  for (const Fixture& fixture : fixtures) {
    std::vector<std::uint8_t> bytes = fixture.generate();
    const fs::path path = output_dir / fixture.filename;
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream.is_open()) {
      std::cerr << "cannot write " << path << "\n";
      ++failed;
      continue;
    }
    stream.write(reinterpret_cast<const char*>(bytes.data()),
                 static_cast<std::streamsize>(bytes.size()));
    stream.close();
    if (!stream) {
      std::cerr << "write failed for " << path << "\n";
      ++failed;
      continue;
    }
    std::cout << (fixture.expect_admitted ? "valid  " : "malign ")
              << fixture.filename << " (" << bytes.size() << " bytes)\n";
  }

  return failed == 0 ? 0 : 1;
}
