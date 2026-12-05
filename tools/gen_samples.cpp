// gen_samples - writes the canonical valid micro image and every malicious
// variant as raw .img files into a output directory. Used for manual inspection
// and for cross-validation with system tools such as fsck_exfat.

#include "exfat_micro_image.hpp"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace fs = std::filesystem;

namespace {

bool write_image(const std::string& directory, const std::string& name,
                 const std::vector<std::uint8_t>& data) {
    const fs::path path = fs::path(directory) / name;
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if (!file) {
        std::cerr << "failed to open " << path.string() << "\n";
        return false;
    }
    file.write(reinterpret_cast<const char*>(data.data()),
               static_cast<std::streamsize>(data.size()));
    return static_cast<bool>(file);
}

template <typename Mutation>
void emit(const std::string& directory, const std::string& name,
          const exfat_test::MicroImage& base, Mutation mutate) {
    exfat_test::MicroImage sample = base;
    mutate(sample);
    if (write_image(directory, name, sample.image)) {
        std::cout << "wrote " << name << " (" << sample.image.size() << " bytes)\n";
    }
}

} // namespace

int main(int argc, char** argv) {
    const std::string directory = argc > 1 ? argv[1] : "samples";
    std::error_code error;
    fs::create_directories(directory, error);
    if (error) {
        std::cerr << "cannot create output directory " << directory << ": " << error.message()
                  << "\n";
        return 1;
    }

    const exfat_test::MicroImage valid;
    if (!write_image(directory, "valid.exfat", valid.image)) {
        return 1;
    }
    std::cout << "wrote valid.exfat (" << valid.image.size() << " bytes)\n";

    emit(directory, "boot_signature_bad.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_boot_signature_bad(); });
    emit(directory, "boot_magic_bad.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_boot_magic_bad(); });
    emit(directory, "boot_checksum_mismatch.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_main_boot_region_byte(); });
    emit(directory, "checksum_sector_corrupt.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_checksum_sector_byte(); });
    emit(directory, "backup_boot_mismatch.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_backup_boot_byte(); });
    emit(directory, "fat_heap_overlap.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_fat_heap_overlap(); });
    emit(directory, "shift_bps_invalid.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_bytes_per_sector_shift(8); });
    emit(directory, "cluster_too_large.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_sectors_per_cluster_shift(20); });
    emit(directory, "fat_chain_loop.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_fat_chain_loop(); });
    emit(directory, "cross_link.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_cross_link(); });
    emit(directory, "fat_cluster_out_of_range.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_fat_cluster_out_of_range(); });
    emit(directory, "fat_cluster_below_min.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_fat_cluster_below_minimum(); });
    emit(directory, "nofat_overflow.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_no_fat_chain_overflow(); });
    emit(directory, "dir_set_truncated.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_entry_set_truncated(); });
    emit(directory, "secondary_count_mismatch.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_secondary_count_mismatch(); });
    emit(directory, "name_overflow.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_name_length_overflow(); });
    emit(directory, "entry_checksum_bad.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_entry_set_bad_checksum(); });
    emit(directory, "dir_tree_cycle.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_directory_tree_cycle(); });
    emit(directory, "bitmap_too_small.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_bitmap_too_small(); });
    emit(directory, "bitmap_overflow.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_bitmap_overflow(); });
    emit(directory, "bitmap_conflict.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_bitmap_conflict(); });
    emit(directory, "root_cluster_invalid.exfat", valid,
         [](exfat_test::MicroImage& image) { image.mutate_root_cluster_invalid(); });

    return 0;
}
