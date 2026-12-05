#include "iso9660scan/iso9660_scan.hpp"

#include "sample_scenarios.hpp"
#include "test_util.hpp"

#include <random>

using namespace iso9660scan;
using namespace iso9660test;

namespace {

void assert_scan_survives(const std::vector<std::uint8_t>& image) {
    ScanResult result = scan_bytes(image);
    CHECK(result.scanned);
    CHECK(!result.has_rule(rule::kInternalError));
}

std::vector<std::vector<std::uint8_t>> all_scenario_images() {
    return {
        make_normal_image(),
        make_reloc_benign_image(),
        make_ce_cycle_image(),
        make_ce_oob_image(),
        make_cl_loop_image(),
        make_pl_loop_image(),
        make_overlap_image(),
        make_nm_attacks_image(),
        make_sl_escape_image(),
        make_sl_nul_image(),
        make_sl_component_oob_image(),
        make_endian_disguise_image(),
        make_integer_overflow_image(),
    };
}

}  // namespace

TEST_CASE(empty_and_tiny_buffers_do_not_crash) {
    ScanResult empty = scan_buffer(nullptr, 0);
    CHECK(empty.scanned);
    CHECK(empty.has_rule(rule::kTruncatedImage));

    const std::uint8_t one_byte = 0x42;
    ScanResult one = scan_buffer(&one_byte, 1);
    CHECK(one.scanned);
    CHECK(!one.has_rule(rule::kInternalError));

    std::vector<std::uint8_t> garbage(4096);
    std::mt19937 rng(0x12345678);
    for (std::uint8_t& byte : garbage) byte = static_cast<std::uint8_t>(rng());
    assert_scan_survives(garbage);
}

TEST_CASE(random_buffers_of_various_sizes_do_not_crash) {
    std::mt19937 rng(0xabcdef01u);
    for (int iteration = 0; iteration < 400; ++iteration) {
        const std::size_t size = static_cast<std::size_t>(rng()) % 6000;
        std::vector<std::uint8_t> buffer(size);
        for (std::uint8_t& byte : buffer) byte = static_cast<std::uint8_t>(rng());
        assert_scan_survives(buffer);
    }
}

TEST_CASE(truncated_prefixes_of_normal_image_do_not_crash) {
    const std::vector<std::uint8_t> full = make_normal_image();

    // Every length around the VD/PVD region.
    for (std::size_t length = 0; length <= 40000 && length <= full.size(); ++length) {
        std::vector<std::uint8_t> prefix(full.begin(), full.begin() +
                                                          static_cast<std::ptrdiff_t>(length));
        assert_scan_survives(prefix);
    }
    // Every sector-aligned truncation across the whole image.
    for (std::size_t length = 0; length <= full.size(); length += 2048) {
        std::vector<std::uint8_t> prefix(full.begin(),
                                          full.begin() + static_cast<std::ptrdiff_t>(length));
        assert_scan_survives(prefix);
    }
    // Random intermediate truncations.
    std::mt19937 rng(0x51515151u);
    for (int iteration = 0; iteration < 200; ++iteration) {
        const std::size_t length = static_cast<std::size_t>(rng()) % full.size();
        std::vector<std::uint8_t> prefix(full.begin(),
                                          full.begin() + static_cast<std::ptrdiff_t>(length));
        assert_scan_survives(prefix);
    }
}

TEST_CASE(byte_mutations_of_all_scenarios_do_not_crash) {
    std::mt19937 rng(0x9e3779b9u);
    for (std::vector<std::uint8_t> base : all_scenario_images()) {
        for (int iteration = 0; iteration < 60; ++iteration) {
            std::vector<std::uint8_t> mutated = base;
            const int mutations = 1 + static_cast<int>(rng() % 8);
            for (int m = 0; m < mutations; ++m) {
                const int kind = static_cast<int>(rng() % 4);
                if (mutated.empty()) break;
                const std::size_t position = static_cast<std::size_t>(rng()) % mutated.size();
                if (kind == 0) {
                    mutated[position] = static_cast<std::uint8_t>(rng());
                } else if (kind == 1) {
                    mutated[position] = 0x00;
                } else if (kind == 2) {
                    mutated[position] = 0xff;
                } else if (position < mutated.size()) {
                    mutated.resize(position);  // truncate
                }
            }
            assert_scan_survives(mutated);
        }
    }
}

TEST_CASE(every_built_scenario_scans_without_internal_error) {
    for (const std::vector<std::uint8_t>& image : all_scenario_images()) {
        assert_scan_survives(image);
    }
}

TEST_CASE(short_directory_record_near_stream_start_is_bounded) {
    std::vector<std::uint8_t> image = make_normal_image();
    // The root directory stream begins at LBA 32; shrink its first record's
    // length byte below the 33-byte fixed header.
    CHECK(image.size() > 32u * 2048u);
    image[32u * 2048u] = 5;
    ScanResult result = scan_bytes(image);
    CHECK(result.scanned);
    CHECK(!result.has_rule(rule::kInternalError));
    CHECK(result.has_rule(rule::kDirRecordMalformed));
}
