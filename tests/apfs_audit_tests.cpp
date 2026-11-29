#include "apfs_audit/apfs_audit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

constexpr std::uint32_t kBlockSize = 4096;
constexpr std::uint64_t kBlockCount = 16;
constexpr std::uint64_t kNxsbXid = 10;
constexpr std::uint64_t kNextXid = 100;
constexpr std::uint32_t kObjectTypeBtree = 2;
constexpr std::uint32_t kObjectTypeBtreeNode = 3;
constexpr std::uint32_t kObjectTypeOmap = 0x0b;
constexpr std::uint32_t kObjectTypeFs = 0x0d;
constexpr std::uint32_t kObjectPhysical = 0x40000000;
constexpr std::uint16_t kRootFlag = 1;
constexpr std::uint16_t kLeafFlag = 2;
constexpr std::uint32_t kBtreePhysical = 0x10;

struct Record {
    std::vector<std::uint8_t> key;
    std::vector<std::uint8_t> value;
};

struct NodeOptions {
    bool root = false;
    bool fixed_kv = false;
    bool overlap_value = false;
    std::uint16_t level = 0;
    std::uint32_t object_type = kObjectTypeBtreeNode;
    std::uint32_t btree_flags = 0;
    std::uint32_t key_size = 0;
    std::uint32_t value_size = 0;
};

enum class Scenario {
    valid,
    valid_fixed_omap,
    encrypted_valid,
    checksum_tamper,
    omap_checksum_tamper,
    btree_cycle,
    toc_key_value_overlap,
    encrypted_flag_conflict,
    encryption_mode_missing,
    invalid_protection_class,
    block_count_overflow,
    checkpoint_overlap,
    xid_order_invalid,
    btree_level_skip,
    snapshot_sblock_out_of_range,
    snapshot_xid_future,
    omap_unordered,
    protected_mapping,
    child_out_of_range
};

void store16(std::uint8_t* data, std::uint16_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xffU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
}

void store32(std::uint8_t* data, std::uint32_t value) {
    data[0] = static_cast<std::uint8_t>(value & 0xffU);
    data[1] = static_cast<std::uint8_t>((value >> 8U) & 0xffU);
    data[2] = static_cast<std::uint8_t>((value >> 16U) & 0xffU);
    data[3] = static_cast<std::uint8_t>((value >> 24U) & 0xffU);
}

void store64(std::uint8_t* data, std::uint64_t value) {
    store32(data, static_cast<std::uint32_t>(value & 0xffffffffULL));
    store32(data + 4, static_cast<std::uint32_t>((value >> 32U) & 0xffffffffULL));
}

std::vector<std::uint8_t> bytes16(std::uint64_t first, std::uint64_t second) {
    std::vector<std::uint8_t> value(16, 0);
    store64(value.data(), first);
    store64(value.data() + 8, second);
    return value;
}

std::vector<std::uint8_t> bytes64(std::uint64_t first, std::uint64_t second,
                                  std::uint64_t third) {
    std::vector<std::uint8_t> value(16, 0);
    store32(value.data(), static_cast<std::uint32_t>(first));
    store32(value.data() + 4, static_cast<std::uint32_t>(second));
    store64(value.data() + 8, third);
    return value;
}

std::vector<std::uint8_t> child_oid_bytes(std::uint64_t oid) {
    std::vector<std::uint8_t> value(16, 0);
    store64(value.data(), oid);
    return value;
}

class ImageBuilder {
public:
    ImageBuilder()
        : image_(static_cast<std::size_t>(kBlockSize * kBlockCount), 0) {}

    std::uint8_t* block(std::uint64_t paddr) {
        return image_.data() + static_cast<std::size_t>(paddr * kBlockSize);
    }

    const std::vector<std::uint8_t>& image() const { return image_; }

    std::vector<std::uint8_t>& image() { return image_; }

    void init_object(std::uint64_t paddr, std::uint64_t oid, std::uint64_t xid,
                     std::uint32_t type, std::uint32_t subtype = 0) {
        std::uint8_t* data = block(paddr);
        store64(data + 8, oid);
        store64(data + 16, xid);
        store32(data + 24, type);
        store32(data + 28, subtype);
    }

    void seal(std::uint64_t paddr) {
        std::uint8_t* data = block(paddr);
        const std::uint64_t checksum = apfs_audit::fletcher64(data + 8, kBlockSize - 8);
        store64(data, checksum);
    }

private:
    std::vector<std::uint8_t> image_;
};

void build_btree_node(ImageBuilder& builder, std::uint64_t paddr,
                      std::uint64_t oid, std::uint64_t xid,
                      const std::vector<Record>& records,
                      const NodeOptions& options) {
    std::uint8_t* data = builder.block(paddr);
    builder.init_object(paddr, oid, xid, options.object_type);

    std::uint16_t flags = 0;
    if (options.root) {
        flags = static_cast<std::uint16_t>(flags | kRootFlag);
    }
    if (options.level == 0) {
        flags = static_cast<std::uint16_t>(flags | kLeafFlag);
    }
    if (options.fixed_kv) {
        flags = static_cast<std::uint16_t>(flags | 4U);
    }

    const std::size_t entry_size = options.fixed_kv ? 4U : 8U;
    const std::size_t table_length = records.size() * entry_size;
    const std::size_t table_offset = 56;
    const std::size_t payload_end =
        kBlockSize - (options.root ? static_cast<std::size_t>(40) : 0U);
    const std::size_t data_start = table_offset + table_length;

    store16(data + 32, flags);
    store16(data + 34, options.level);
    store32(data + 36, static_cast<std::uint32_t>(records.size()));
    store16(data + 40, static_cast<std::uint16_t>(table_offset));
    store16(data + 42, static_cast<std::uint16_t>(table_length));

    std::vector<std::size_t> key_offsets(records.size(), 0);
    std::vector<std::size_t> value_offsets(records.size(), 0);
    std::vector<std::size_t> key_lengths(records.size(), 0);
    std::vector<std::size_t> value_lengths(records.size(), 0);

    std::size_t key_cursor = 0;
    std::size_t value_cursor = payload_end;
    for (std::size_t index = 0; index < records.size(); ++index) {
        key_offsets[index] = key_cursor;
        key_lengths[index] =
            options.fixed_kv ? options.key_size : records[index].key.size();
        if (key_cursor + key_lengths[index] > payload_end - data_start) {
            std::cerr << "test fixture key data overflow\n";
            std::exit(2);
        }
        key_cursor += key_lengths[index];

        value_lengths[index] =
            options.fixed_kv ? options.value_size : records[index].value.size();
        value_cursor -= value_lengths[index];
        if (value_cursor < data_start) {
            std::cerr << "test fixture value data overflow\n";
            std::exit(2);
        }
        value_offsets[index] = payload_end - value_cursor;

        if (!options.fixed_kv) {
            const std::size_t toc = table_offset + index * entry_size;
            store16(data + toc, static_cast<std::uint16_t>(key_offsets[index]));
            store16(data + toc + 2, static_cast<std::uint16_t>(key_lengths[index]));
            store16(data + toc + 4, static_cast<std::uint16_t>(value_offsets[index]));
            store16(data + toc + 6, static_cast<std::uint16_t>(value_lengths[index]));
        } else {
            const std::size_t toc = table_offset + index * entry_size;
            store16(data + toc, static_cast<std::uint16_t>(key_offsets[index]));
            store16(data + toc + 2, static_cast<std::uint16_t>(value_offsets[index]));
        }

        if (key_lengths[index] != 0) {
            std::copy_n(records[index].key.begin(),
                        static_cast<std::ptrdiff_t>(key_lengths[index]),
                        data + data_start + key_offsets[index]);
        }
        if (value_lengths[index] != 0) {
            std::copy_n(records[index].value.begin(),
                        static_cast<std::ptrdiff_t>(value_lengths[index]),
                        data + payload_end - value_offsets[index]);
        }
    }

    if (options.overlap_value && !records.empty() && !options.fixed_kv) {
        const std::size_t toc = table_offset;
        const std::size_t overlapping_offset = payload_end - data_start;
        store16(data + toc + 4,
                static_cast<std::uint16_t>(overlapping_offset));
    }

    if (options.root) {
        std::uint8_t* info = data + payload_end;
        store32(info, options.btree_flags);
        store32(info + 4, kBlockSize);
        store32(info + 8, options.key_size);
        store32(info + 12, options.value_size);
    }
    builder.seal(paddr);
}

std::vector<Record> omap_records(Scenario scenario, std::uint64_t volume_paddr) {
    std::vector<Record> records;
    records.push_back(
        Record{bytes16(900, kNxsbXid), bytes64(0, 1, 2)});
    records.push_back(
        Record{bytes16(1000, kNxsbXid), bytes64(0, 1, volume_paddr)});
    if (scenario == Scenario::protected_mapping) {
        records.back().value = bytes64(0, 1, 1);
    }
    records.push_back(
        Record{bytes16(1001, kNxsbXid), bytes64(0, 1, 7)});
    records.push_back(
        Record{bytes16(1002, kNxsbXid), bytes64(0, 1, 8)});
    records.push_back(
        Record{bytes16(2000, kNxsbXid), bytes64(0, 1, 6)});
    if (scenario == Scenario::omap_unordered) {
        std::swap(records[1], records[2]);
    }
    return records;
}

std::vector<Record> snapshot_records(Scenario scenario) {
    Record record;
    std::uint64_t xid = 50;
    if (scenario == Scenario::snapshot_xid_future) {
        xid = kNextXid + 1;
    }
    record.key = bytes16((1ULL << 60U) | xid, 0);
    record.key.resize(8);

    record.value.assign(55, 0);
    store64(record.value.data(), 1001);
    store64(record.value.data() + 8,
            scenario == Scenario::snapshot_sblock_out_of_range
                ? 0xfffffffffffffff0ULL
                : 1002ULL);
    store32(record.value.data() + 40, kObjectTypeBtree | kObjectPhysical);
    store16(record.value.data() + 48, 5);
    record.value[50] = 's';
    record.value[51] = 'n';
    record.value[52] = 'a';
    record.value[53] = 'p';
    record.value[54] = 0;
    return {record};
}

std::vector<std::uint8_t> make_image(Scenario scenario) {
    ImageBuilder builder;

    builder.init_object(0, 1, kNxsbXid, 1);
    std::uint8_t* nxsb = builder.block(0);
    store32(nxsb + 32, apfs_audit::kNxsbMagic);
    store32(nxsb + 36, kBlockSize);
    store64(nxsb + 40, kBlockCount);
    store64(nxsb + 96, scenario == Scenario::checksum_tamper
                           ? kNextXid + 1
                           : kNextXid);
    if (scenario == Scenario::block_count_overflow) {
        store64(nxsb + 40, 0xffffffffffffffffULL);
    }
    if (scenario == Scenario::xid_order_invalid) {
        store64(nxsb + 96, kNxsbXid);
    }
    store32(nxsb + 104, 1);
    store32(nxsb + 108, 1);
    store64(nxsb + 112, 0);
    store64(nxsb + 120, 1);
    if (scenario == Scenario::checkpoint_overlap) {
        store64(nxsb + 120, 0);
    }
    store32(nxsb + 128, 0);
    store32(nxsb + 132, 0);
    store32(nxsb + 136, 0);
    store32(nxsb + 140, 1);
    store32(nxsb + 144, 0);
    store32(nxsb + 148, 1);
    store64(nxsb + 160, 900);
    store32(nxsb + 180, 1);
    store64(nxsb + 184, 1000);
    builder.seal(0);

    builder.init_object(2, 900, kNxsbXid, kObjectTypeOmap);
    store32(builder.block(2) + 40, kObjectTypeBtree | kObjectPhysical);
    store64(builder.block(2) + 48, 3);
    builder.seal(2);

    std::uint64_t child_oid = 4;
    if (scenario == Scenario::btree_cycle) {
        child_oid = 3;
    } else if (scenario == Scenario::child_out_of_range) {
        child_oid = 10000;
    }
    std::vector<Record> root_records;
    root_records.push_back(
        Record{bytes16(1000, kNxsbXid), child_oid_bytes(child_oid)});
    const std::uint16_t root_level =
        scenario == Scenario::btree_level_skip ? static_cast<std::uint16_t>(2)
                                               : static_cast<std::uint16_t>(1);
    const NodeOptions root_options{true, false, false, root_level, kObjectTypeBtree,
                                   kBtreePhysical, 16, 16};
    build_btree_node(builder, 3, 3, kNxsbXid, root_records, root_options);

    const NodeOptions leaf_options{false,
                                   scenario == Scenario::valid_fixed_omap,
                                   scenario == Scenario::toc_key_value_overlap,
                                   0, kObjectTypeBtreeNode, 0, 16, 16};
    build_btree_node(builder, 4, 4, kNxsbXid, omap_records(scenario, 5),
                     leaf_options);

    builder.init_object(5, 1000, kNxsbXid, kObjectTypeFs);
    std::uint8_t* volume = builder.block(5);
    store32(volume + 32, apfs_audit::kApsbMagic);
    store64(volume + 124, 0x00000002ULL);
    store64(volume + 152, 2000);
    store64(volume + 264, 1);
    if (scenario == Scenario::encrypted_valid
        || scenario == Scenario::invalid_protection_class) {
        store64(volume + 264, 8);
        store32(volume + 100, 1);
        store32(volume + 104,
                scenario == Scenario::invalid_protection_class ? 5U : 3U);
        store16(volume + 114, 32);
    }
    if (scenario == Scenario::encryption_mode_missing) {
        store64(volume + 264, 0);
        store32(volume + 100, 1);
        store32(volume + 104, 3);
        store16(volume + 114, 32);
    }
    if (scenario == Scenario::encrypted_flag_conflict) {
        store32(volume + 100, 1);
        store32(volume + 104, 3);
        store16(volume + 114, 32);
    }
    builder.seal(5);

    const NodeOptions snapshot_options{true, false, false, 0, kObjectTypeBtree,
                                       kBtreePhysical, 8, 55};
    build_btree_node(builder, 6, 2000, kNxsbXid, snapshot_records(scenario),
                     snapshot_options);

    const NodeOptions empty_tree_options{true, false, false, 0, kObjectTypeBtree,
                                         kBtreePhysical, 16, 16};
    build_btree_node(builder, 7, 1001, kNxsbXid, {}, empty_tree_options);

    builder.init_object(8, 1002, 50, kObjectTypeFs);
    store32(builder.block(8) + 32, apfs_audit::kApsbMagic);
    store64(builder.block(8) + 264, 1);
    builder.seal(8);

    if (scenario == Scenario::checksum_tamper) {
        builder.block(0)[300] ^= 0x01U;
    }
    if (scenario == Scenario::omap_checksum_tamper) {
        builder.block(2)[128] ^= 0x01U;
    }
    return builder.image();
}

bool has_code(const apfs_audit::Report& report, apfs_audit::ErrorCode code) {
    for (const apfs_audit::Issue& issue : report.issues) {
        if (issue.code == code) {
            return true;
        }
    }
    return false;
}

void print_issues(const apfs_audit::Report& report) {
    for (const apfs_audit::Issue& issue : report.issues) {
        std::cerr << "  " << apfs_audit::error_code_name(issue.code)
                  << " block=" << issue.block << " oid=" << issue.oid
                  << " detail=" << issue.detail << '\n';
    }
}

int failures = 0;

void expect(bool condition, const std::string& message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

void expect_rejected(Scenario scenario, apfs_audit::ErrorCode code,
                     const std::string& message) {
    const std::vector<std::uint8_t> image = make_image(scenario);
    const apfs_audit::Report report =
        apfs_audit::audit_apfs_image(image.data(), image.size());
    expect(!report.ok(), message + " must fail");
    expect(has_code(report, code), message + " must report " +
                                        apfs_audit::error_code_name(code));
    if (!has_code(report, code)) {
        print_issues(report);
    }
}

}  // namespace

int main() {
    const std::uint8_t single_word[4] = {1, 0, 0, 0};
    expect(apfs_audit::fletcher64(single_word, sizeof(single_word))
               == 0x0000000100000001ULL,
           "Fletcher-64 single-word vector");
    expect(apfs_audit::fletcher64(nullptr, 16) == 0,
           "Fletcher-64 null input is rejected");
    const apfs_audit::Report empty_report = apfs_audit::audit_apfs_image(nullptr, 0);
    expect(has_code(empty_report, apfs_audit::ErrorCode::invalid_argument),
           "empty image is rejected");

    const std::vector<std::uint8_t> valid = make_image(Scenario::valid);
    const apfs_audit::Report valid_report =
        apfs_audit::audit_apfs_image(valid.data(), valid.size());
    expect(valid_report.ok(), "valid APFS fixture must pass");
    if (!valid_report.ok()) {
        print_issues(valid_report);
    }
    expect(valid_report.volumes_checked == 1, "one volume must be audited");
    expect(valid_report.snapshots_checked == 1, "one snapshot must be audited");
    expect(valid_report.snapshot_references_checked == 2,
           "both snapshot references must be checked");
    expect(valid_report.omap_mappings_checked == 5, "all Omap mappings must be checked");
    expect(valid_report.btree_nodes_checked == 3,
           "container and snapshot trees must be walked");

    const std::vector<std::uint8_t> fixed_omap = make_image(Scenario::valid_fixed_omap);
    const apfs_audit::Report fixed_omap_report =
        apfs_audit::audit_apfs_image(fixed_omap.data(), fixed_omap.size());
    expect(fixed_omap_report.ok(), "fixed-size Omap TOC must pass");
    if (!fixed_omap_report.ok()) {
        print_issues(fixed_omap_report);
    }

    const std::vector<std::uint8_t> encrypted = make_image(Scenario::encrypted_valid);
    const apfs_audit::Report encrypted_report =
        apfs_audit::audit_apfs_image(encrypted.data(), encrypted.size());
    expect(encrypted_report.ok(), "consistent encrypted volume must pass");

    expect_rejected(Scenario::checksum_tamper, apfs_audit::ErrorCode::checksum_mismatch,
                    "NXSB Fletcher-64 tamper");
    expect_rejected(Scenario::omap_checksum_tamper,
                    apfs_audit::ErrorCode::checksum_mismatch,
                    "Omap Fletcher-64 tamper");
    expect_rejected(Scenario::btree_cycle, apfs_audit::ErrorCode::btree_cycle,
                    "Omap B-tree physical loop");
    expect_rejected(Scenario::toc_key_value_overlap,
                    apfs_audit::ErrorCode::btree_toc_invalid,
                    "TOC/key-value overlap");
    expect_rejected(Scenario::encrypted_flag_conflict,
                    apfs_audit::ErrorCode::encryption_state_invalid,
                    "APSB encryption downgrade");
    expect_rejected(Scenario::encryption_mode_missing,
                    apfs_audit::ErrorCode::encryption_state_invalid,
                    "missing APSB encryption mode");
    expect_rejected(Scenario::invalid_protection_class,
                    apfs_audit::ErrorCode::encryption_state_invalid,
                    "illegal APSB key protection class");
    expect_rejected(Scenario::block_count_overflow,
                    apfs_audit::ErrorCode::invalid_image_bounds,
                    "nx_block_count overflow");
    expect_rejected(Scenario::checkpoint_overlap,
                    apfs_audit::ErrorCode::checkpoint_overlap,
                    "checkpoint area overlap");
    expect_rejected(Scenario::xid_order_invalid,
                    apfs_audit::ErrorCode::invalid_xid,
                    "NXSB xid ordering");
    expect_rejected(Scenario::btree_level_skip,
                    apfs_audit::ErrorCode::btree_level_invalid,
                    "B-tree level skip");
    expect_rejected(Scenario::snapshot_sblock_out_of_range,
                    apfs_audit::ErrorCode::snapshot_reference_invalid,
                    "snapshot sblock out of range");
    expect_rejected(Scenario::snapshot_xid_future,
                    apfs_audit::ErrorCode::snapshot_xid_invalid,
                    "snapshot xid beyond nx_next_xid");
    expect_rejected(Scenario::omap_unordered,
                    apfs_audit::ErrorCode::btree_key_order_invalid,
                    "unordered Omap keys");
    expect_rejected(Scenario::protected_mapping,
                    apfs_audit::ErrorCode::protected_block_mapping,
                    "Omap mapping into checkpoint data");
    expect_rejected(Scenario::child_out_of_range,
                    apfs_audit::ErrorCode::block_out_of_range,
                    "B-tree child beyond nx_block_count");

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all APFS audit tests passed\n";
    return 0;
}
