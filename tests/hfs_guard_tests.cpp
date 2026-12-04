#include "hfs_guard/hfs_guard.hpp"
#include "hfs_test_image.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

namespace {

int failures = 0;

void fail(const char* test, const std::string& message) {
    ++failures;
    std::cerr << "FAIL " << test << ": " << message << '\n';
}

void dump_result(const hfs_guard::ScanResult& result) {
    for (const hfs_guard::Violation& violation : result.violations) {
        std::cerr << "  " << hfs_guard::to_string(violation.code)
                  << " tree=" << hfs_guard::to_string(violation.tree)
                  << " offset=" << violation.offset;
        if (violation.node != hfs_guard::kNoNode) {
            std::cerr << " node=" << violation.node;
        }
        if (violation.record != hfs_guard::kNoRecord) {
            std::cerr << " record=" << violation.record;
        }
        std::cerr << " " << violation.detail << '\n';
    }
}

void expect_clean(const char* test, const hfs_test::TestImage& image) {
    hfs_guard::ScanResult result = hfs_guard::scan(image.bytes);
    if (!result.clean()) {
        fail(test, "expected a clean scan");
        dump_result(result);
    }
}

void expect_code(const char* test, const hfs_test::TestImage& image,
                 hfs_guard::ViolationCode code,
                 const char* expected_tree = nullptr) {
    hfs_guard::ScanResult result = hfs_guard::scan(image.bytes);
    const hfs_guard::Violation* violation = result.first(code);
    if (violation == nullptr) {
        fail(test, std::string("missing violation ") +
                       hfs_guard::to_string(code));
        dump_result(result);
        return;
    }
    if (expected_tree != nullptr &&
        std::string(hfs_guard::to_string(violation->tree)) != expected_tree) {
        fail(test, std::string("violation ") +
                       hfs_guard::to_string(code) + " has tree " +
                       hfs_guard::to_string(violation->tree));
    }
}

void expect_code_at(const char* test, const hfs_test::TestImage& image,
                    hfs_guard::ViolationCode code, std::size_t offset) {
    hfs_guard::ScanResult result = hfs_guard::scan(image.bytes);
    const hfs_guard::Violation* violation = result.first(code);
    if (violation == nullptr) {
        fail(test, std::string("missing violation ") +
                       hfs_guard::to_string(code));
        dump_result(result);
        return;
    }
    if (violation->offset != offset) {
        fail(test, std::string("violation ") +
                       hfs_guard::to_string(code) + " offset " +
                       std::to_string(violation->offset) + " != " +
                       std::to_string(offset));
        dump_result(result);
    }
}

std::size_t catalog_index_child(const hfs_test::TestImage& image,
                                std::uint16_t record) {
    const std::size_t node = image.catalog_node(1);
    const std::size_t start = image.get16(
        image.catalog_offset_entry(1, record));
    return node + start + 2U + image.get16(node + start);
}

void test_clean_images() {
    expect_clean("normal H+ image", hfs_test::make_normal_image(false));
    expect_clean("normal HX image", hfs_test::make_normal_image(true));
}

void test_volume_headers() {
    hfs_test::TestImage image = hfs_test::make_normal_image();
    image.set16(image.primary_header, 0x4244);
    expect_code("bad primary signature", image,
                hfs_guard::ViolationCode::volume_signature_invalid,
                "volume_header");

    image = hfs_test::make_normal_image();
    image.set32(image.alternate_header + 44, 127);
    expect_code("alternate header mismatch", image,
                hfs_guard::ViolationCode::volume_header_mismatch,
                "volume_header");

    image = hfs_test::make_normal_image();
    image.set32(image.primary_header + 44, 0xFFFFFFFF);
    expect_code("truncated volume geometry", image,
                hfs_guard::ViolationCode::image_truncated,
                "volume_header");
}

void test_btree_links() {
    hfs_test::TestImage image = hfs_test::make_normal_image();
    image.set32(image.catalog_node(2), 2);
    expect_code("fLink self cycle", image,
                hfs_guard::ViolationCode::btree_node_link_cycle,
                "catalog");

    image = hfs_test::make_normal_image();
    image.set32(image.catalog_node(3) + 4, 3);
    expect_code("bLink self cycle", image,
                hfs_guard::ViolationCode::btree_node_link_cycle,
                "catalog");

    image = hfs_test::make_normal_image();
    image.set32(image.extents_node(2), 0xFFFFFFFF);
    expect_code("fLink out of range", image,
                hfs_guard::ViolationCode::btree_node_link_invalid,
                "extents_overflow");
}

void test_btree_records() {
    hfs_test::TestImage image = hfs_test::make_normal_image();
    image.set16(image.catalog_offset_entry(2, 1), 0xFFFF);
    expect_code_at("record offset out of bounds", image,
                   hfs_guard::ViolationCode::btree_record_offset_invalid,
                   image.catalog_offset_entry(2, 1));

    image = hfs_test::make_normal_image();
    image.set16(image.catalog_offset_entry(2, 1), 14);
    expect_code_at("record intervals overlap", image,
                   hfs_guard::ViolationCode::btree_record_overlap,
                   image.catalog_offset_entry(2, 0));

    image = hfs_test::make_normal_image();
    image.set16(image.catalog_node(2) + 10, 4000);
    expect_code("record count exceeds table", image,
                hfs_guard::ViolationCode::btree_record_count_invalid,
                "catalog");

    image = hfs_test::make_normal_image();
    image.bytes[image.catalog_node(2) + 9] = 7;
    expect_code("leaf height invalid", image,
                hfs_guard::ViolationCode::btree_height_invalid, "catalog");

    image = hfs_test::make_normal_image();
    image.set32(catalog_index_child(image, 0), 1);
    expect_code("index child cycle", image,
                hfs_guard::ViolationCode::btree_index_cycle, "catalog");
}

void test_extent_attacks() {
    hfs_test::TestImage image = hfs_test::make_normal_image();
    const std::size_t inline_extent =
        image.catalog_extent("file16", 0);
    image.set32(inline_extent, 0xFFFFFFF0);
    image.set32(inline_extent + 4, 0x20);
    expect_code_at("inline extent 32-bit wrap", image,
                   hfs_guard::ViolationCode::fork_extent_wrap,
                   inline_extent);

    image = hfs_test::make_normal_image();
    const std::size_t overflow_extent =
        image.extents_extent("file18", 0);
    image.set32(overflow_extent, 0xFFFFFFFF);
    image.set32(overflow_extent + 4, 1);
    expect_code_at("overflow extent 32-bit wrap", image,
                   hfs_guard::ViolationCode::fork_extent_wrap,
                   overflow_extent);

    image = hfs_test::make_normal_image();
    const std::size_t aliased_extent =
        image.catalog_extent("file17", 0);
    image.set32(aliased_extent, 60);
    image.set32(aliased_extent + 4, 1);
    expect_code_at("extent alias", image,
                   hfs_guard::ViolationCode::extent_alias,
                   aliased_extent);
}

void test_cnid_cycles() {
    hfs_test::TestImage image = hfs_test::make_normal_image();
    const hfs_test::RecordRef& folder =
        image.catalog_records.at("folder18");
    image.set32(folder.record_offset + 2, 25);
    expect_code("folder CNID cycle", image,
                hfs_guard::ViolationCode::cnid_cycle, "catalog");

    image = hfs_test::make_normal_image();
    const hfs_test::RecordRef& first_link =
        image.catalog_records.at("file20");
    const hfs_test::RecordRef& second_link =
        image.catalog_records.at("file22");
    image.set32(first_link.data_offset + 44, 22);
    image.set32(second_link.data_offset + 44, 20);
    expect_code("hard-link indirect CNID cycle", image,
                hfs_guard::ViolationCode::cnid_cycle, "catalog");

    image = hfs_test::make_normal_image();
    const hfs_test::RecordRef& folder_link =
        image.catalog_records.at("folder25");
    const hfs_test::RecordRef& folder_inode =
        image.catalog_records.at("folder26");
    image.set16(folder_link.data_offset + 2, 0x0020);
    image.set32(folder_link.data_offset + 44, 26);
    image.set16(folder_inode.data_offset + 2, 0x0020);
    image.set32(folder_inode.data_offset + 44, 25);
    expect_code("directory hard-link CNID cycle", image,
                hfs_guard::ViolationCode::cnid_cycle, "catalog");
}

void test_file_api() {
    const char* tmpdir = std::getenv("TMPDIR");
    if (tmpdir == nullptr || *tmpdir == '\0') {
        std::cerr << "SKIP file API: TMPDIR is not set\n";
        return;
    }
    const std::string path =
        std::string(tmpdir) + "/hfs_guard_normal_sample.img";
    hfs_test::TestImage image = hfs_test::make_normal_image();
    {
        std::ofstream stream(path, std::ios::binary);
        stream.write(reinterpret_cast<const char*>(image.bytes.data()),
                     static_cast<std::streamsize>(image.bytes.size()));
    }
    hfs_guard::ScanResult result = hfs_guard::scan_file(path);
    if (!result.clean()) {
        fail("file API", "scan_file rejected a normal sample");
        dump_result(result);
    }
    std::remove(path.c_str());
}

void test_malformed_mutation_robustness() {
    std::uint32_t state = 0xC0FFEEU;
    auto next = [&state]() {
        state ^= state << 13U;
        state ^= state >> 17U;
        state ^= state << 5U;
        return state;
    };
    const hfs_test::TestImage baseline = hfs_test::make_normal_image();
    for (std::size_t iteration = 0; iteration < 256; ++iteration) {
        hfs_test::TestImage image = baseline;
        const std::size_t writes = 1 + next() % 8U;
        for (std::size_t i = 0; i < writes; ++i) {
            const std::size_t offset = next() % image.bytes.size();
            image.bytes[offset] = static_cast<std::uint8_t>(next());
        }
        hfs_guard::ScanResult result = hfs_guard::scan(image.bytes);
        if (result.violations.size() >
            hfs_guard::ScanOptions().max_findings) {
            fail("mutation robustness", "finding limit was not honored");
            return;
        }
    }

    for (std::size_t size = 0; size < 2048; size += 127) {
        hfs_guard::ScanResult result =
            hfs_guard::scan(baseline.bytes.data(), size);
        if (result.clean()) {
            fail("truncation robustness", "truncated image was reported clean");
            return;
        }
    }
}

} // namespace

int main() {
    test_clean_images();
    test_volume_headers();
    test_btree_links();
    test_btree_records();
    test_extent_attacks();
    test_cnid_cycles();
    test_file_api();
    test_malformed_mutation_robustness();
    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all HFS+ guard tests passed\n";
    return 0;
}
