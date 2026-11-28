#include "ntfs_forensics.hpp"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

using Bytes = std::vector<std::uint8_t>;
using ntfs::AnalysisReport;
using ntfs::Attribute;
using ntfs::BootSector;
using ntfs::DataRun;
using ntfs::MftRecord;
using ntfs::Runlist;
using ntfs::StatusCode;

constexpr std::uint64_t kBytesPerSector = 512;
constexpr std::uint64_t kRecordSize = 1024;
constexpr std::uint64_t kMftCluster = 4;
constexpr std::uint64_t kMftOffset = kMftCluster * kBytesPerSector;

int failures = 0;

void check(bool condition, std::string_view message) {
    if (!condition) {
        ++failures;
        std::cerr << "FAIL: " << message << '\n';
    }
}

void put_u16(Bytes& bytes, std::size_t offset, std::uint16_t value) {
    bytes[offset] = static_cast<std::uint8_t>(value & 0xFFU);
    bytes[offset + 1U] =
        static_cast<std::uint8_t>((value >> 8U) & 0xFFU);
}

void put_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    for (std::uint32_t index = 0; index < 4U; ++index) {
        bytes[offset + static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>(
                (value >> (index * 8U)) & 0xFFU);
    }
}

void put_u64(Bytes& bytes, std::size_t offset, std::uint64_t value) {
    for (std::uint32_t index = 0; index < 8U; ++index) {
        bytes[offset + static_cast<std::size_t>(index)] =
            static_cast<std::uint8_t>(
                (value >> (index * 8U)) & 0xFFU);
    }
}

std::size_t align8(std::size_t value) {
    return (value + 7U) & ~static_cast<std::size_t>(7U);
}

Bytes ascii_utf16(std::string_view text) {
    Bytes output;
    output.reserve(text.size() * 2U);
    for (const char character : text) {
        output.push_back(static_cast<std::uint8_t>(character));
        output.push_back(0U);
    }
    return output;
}

Bytes make_image(std::uint64_t total_sectors,
                 std::int8_t clusters_per_record = -10) {
    Bytes image(
        static_cast<std::size_t>(total_sectors * kBytesPerSector), 0U);
    const char oem[] = "NTFS    ";
    for (std::size_t index = 0; index < 8U; ++index) {
        image[3U + index] = static_cast<std::uint8_t>(oem[index]);
    }
    put_u16(image, 0x0B, static_cast<std::uint16_t>(kBytesPerSector));
    image[0x0D] = 1U;
    put_u64(image, 0x28, total_sectors);
    put_u64(image, 0x30, kMftCluster);
    put_u64(image, 0x38, 1U);
    image[0x40] = static_cast<std::uint8_t>(clusters_per_record);
    image[510] = 0x55U;
    image[511] = 0xAAU;
    return image;
}

Bytes make_resident_attribute(std::uint32_t type, std::string_view name,
                              const Bytes& value,
                              std::uint16_t attribute_id = 0U) {
    const Bytes name_units = ascii_utf16(name);
    const std::size_t name_offset = 24U;
    const std::size_t value_offset = name_offset + name_units.size();
    const std::size_t length = align8(value_offset + value.size());
    Bytes attribute(length, 0U);
    put_u32(attribute, 0, type);
    put_u32(attribute, 4, static_cast<std::uint32_t>(length));
    attribute[8] = 0U;
    attribute[9] = static_cast<std::uint8_t>(name.size());
    put_u16(attribute, 10,
            name.empty() ? 0U : static_cast<std::uint16_t>(name_offset));
    put_u16(attribute, 12, 0U);
    put_u16(attribute, 14, attribute_id);
    put_u32(attribute, 0x10, static_cast<std::uint32_t>(value.size()));
    put_u16(attribute, 0x14, static_cast<std::uint16_t>(value_offset));
    if (!name.empty()) {
        std::copy(name_units.begin(), name_units.end(),
                  attribute.begin() +
                      static_cast<std::ptrdiff_t>(name_offset));
    }
    if (!value.empty()) {
        std::copy(value.begin(), value.end(),
                  attribute.begin() +
                      static_cast<std::ptrdiff_t>(value_offset));
    }
    return attribute;
}

struct RunSpec {
    std::uint64_t cluster_count = 0;
    std::int64_t lcn = 0;
    bool sparse = false;
};

std::uint8_t unsigned_field_size(std::uint64_t value) {
    std::uint8_t size = 1U;
    while (size < 8U &&
           (value >> (static_cast<std::uint32_t>(size) * 8U)) != 0U) {
        ++size;
    }
    return size;
}

std::uint8_t signed_field_size(std::int64_t value) {
    for (std::uint8_t size = 1U; size < 8U; ++size) {
        const std::uint32_t bits =
            static_cast<std::uint32_t>(size) * 8U;
        const std::int64_t minimum = -(std::int64_t{1} << (bits - 1U));
        const std::int64_t maximum =
            (std::int64_t{1} << (bits - 1U)) - 1;
        if (value >= minimum && value <= maximum) {
            return size;
        }
    }
    return 8U;
}

void append_unsigned_field(Bytes& output, std::uint64_t value,
                           std::uint8_t byte_count) {
    for (std::uint8_t index = 0; index < byte_count; ++index) {
        const std::uint32_t shift =
            static_cast<std::uint32_t>(index) * 8U;
        output.push_back(static_cast<std::uint8_t>(
            (value >> shift) & 0xFFU));
    }
}

Bytes encode_runlist(const std::vector<RunSpec>& runs) {
    Bytes encoded;
    std::int64_t previous_lcn = 0;
    for (const RunSpec& run : runs) {
        const std::uint8_t length_size =
            unsigned_field_size(run.cluster_count);
        std::uint8_t offset_size = 0U;
        std::int64_t delta = 0;
        if (!run.sparse) {
            delta = run.lcn - previous_lcn;
            offset_size = signed_field_size(delta);
            previous_lcn = run.lcn;
        }
        encoded.push_back(static_cast<std::uint8_t>(
            (offset_size << 4U) | length_size));
        append_unsigned_field(encoded, run.cluster_count, length_size);
        if (!run.sparse) {
            append_unsigned_field(encoded, static_cast<std::uint64_t>(delta),
                                  offset_size);
        }
    }
    encoded.push_back(0U);
    return encoded;
}

Bytes make_nonresident_attribute(std::uint32_t type, std::string_view name,
                                 const std::vector<RunSpec>& runs,
                                 std::uint64_t real_size,
                                 std::uint16_t attribute_id = 0U) {
    const Bytes name_units = ascii_utf16(name);
    const std::size_t name_offset = 64U;
    const std::size_t runlist_offset = name_offset + name_units.size();
    const Bytes runlist = encode_runlist(runs);
    const std::size_t length =
        align8(runlist_offset + runlist.size());
    Bytes attribute(length, 0U);
    put_u32(attribute, 0, type);
    put_u32(attribute, 4, static_cast<std::uint32_t>(length));
    attribute[8] = 1U;
    attribute[9] = static_cast<std::uint8_t>(name.size());
    put_u16(attribute, 10,
            name.empty() ? 0U : static_cast<std::uint16_t>(name_offset));
    put_u16(attribute, 12, 0U);
    put_u16(attribute, 14, attribute_id);

    std::uint64_t total_clusters = 0;
    for (const RunSpec& run : runs) {
        total_clusters += run.cluster_count;
    }
    put_u64(attribute, 0x10, 0U);
    put_u64(attribute, 0x18,
            total_clusters == 0U ? 0U : total_clusters - 1U);
    put_u16(attribute, 0x20,
            static_cast<std::uint16_t>(runlist_offset));
    const std::uint64_t allocated = total_clusters * kBytesPerSector;
    put_u64(attribute, 0x28, allocated);
    put_u64(attribute, 0x30, real_size);
    put_u64(attribute, 0x38, real_size);
    if (!name.empty()) {
        std::copy(name_units.begin(), name_units.end(),
                  attribute.begin() +
                      static_cast<std::ptrdiff_t>(name_offset));
    }
    std::copy(runlist.begin(), runlist.end(),
              attribute.begin() +
                  static_cast<std::ptrdiff_t>(runlist_offset));
    return attribute;
}

Bytes make_file_name_attribute(std::uint64_t parent, std::string_view name,
                               bool directory,
                               std::uint16_t attribute_id = 0U) {
    const Bytes name_units = ascii_utf16(name);
    Bytes value(0x42U + name_units.size(), 0U);
    put_u64(value, 0, parent);
    put_u32(value, 0x38, directory ? ntfs::kFileAttributeDirectory : 0U);
    value[0x40] = static_cast<std::uint8_t>(name.size());
    value[0x41] = 1U;
    std::copy(name_units.begin(), name_units.end(),
              value.begin() + 0x42);
    return make_resident_attribute(ntfs::kAttributeFileName, "", value,
                                   attribute_id);
}

Bytes make_record(const std::vector<Bytes>& attributes,
                  std::uint16_t flags = 1U,
                  std::uint16_t sequence = 7U) {
    Bytes record(static_cast<std::size_t>(kRecordSize), 0U);
    record[0] = static_cast<std::uint8_t>('F');
    record[1] = static_cast<std::uint8_t>('I');
    record[2] = static_cast<std::uint8_t>('L');
    record[3] = static_cast<std::uint8_t>('E');
    const std::uint16_t usa_offset = 0x30U;
    const std::uint16_t usa_count = 3U;
    put_u16(record, 0x04, usa_offset);
    put_u16(record, 0x06, usa_count);
    put_u64(record, 0x08, 1U);
    put_u16(record, 0x10, sequence);
    put_u16(record, 0x12, 1U);
    put_u16(record, 0x14, 0x38U);
    put_u16(record, 0x16, flags);

    std::size_t position = 0x38U;
    for (const Bytes& attribute : attributes) {
        if (position + attribute.size() > record.size()) {
            return {};
        }
        std::copy(attribute.begin(), attribute.end(),
                  record.begin() +
                      static_cast<std::ptrdiff_t>(position));
        position += attribute.size();
    }
    const std::size_t end_marker = position;
    put_u32(record, end_marker, ntfs::kAttributeEnd);
    const std::size_t bytes_in_use = align8(end_marker + 4U);
    put_u32(record, 0x18, static_cast<std::uint32_t>(bytes_in_use));
    put_u32(record, 0x1C, static_cast<std::uint32_t>(record.size()));
    put_u64(record, 0x20, 0U);
    put_u16(record, 0x28, 0U);

    const std::uint16_t update_sequence = 0x1234U;
    put_u16(record, usa_offset, update_sequence);
    put_u16(record, usa_offset + 2U, 0U);
    put_u16(record, usa_offset + 4U, 0U);
    put_u16(record, 510U, update_sequence);
    put_u16(record, 1022U, update_sequence);
    return record;
}

void place_record(Bytes& image, std::uint64_t record_number,
                  const Bytes& record) {
    const std::uint64_t offset =
        kMftOffset + record_number * kRecordSize;
    std::copy(record.begin(), record.end(),
              image.begin() +
                  static_cast<std::ptrdiff_t>(offset));
}

Bytes resident_data(const Bytes& value, std::uint16_t id = 0U) {
    return make_resident_attribute(ntfs::kAttributeData, "", value, id);
}

Bytes nonresident_data(const std::vector<RunSpec>& runs,
                       std::uint64_t real_size, std::uint16_t id = 0U) {
    return make_nonresident_attribute(ntfs::kAttributeData, "", runs,
                                      real_size, id);
}

void test_boot_and_record_parsing() {
    Bytes image = make_image(128U);
    const Bytes record0 = make_record({});
    const Bytes record1 =
        make_record({resident_data(Bytes{'h', 'e', 'l', 'l', 'o'})});
    const Bytes record2 =
        make_record({nonresident_data({{2U, 50, false}}, 1000U)});
    place_record(image, 0U, record0);
    place_record(image, 1U, record1);
    place_record(image, 2U, record2);

    const ntfs::Result<BootSector> boot_result =
        ntfs::parse_boot_sector(image);
    check(boot_result.ok(), "valid boot sector parses");
    if (boot_result.ok()) {
        check(boot_result.value().mft_record_size == 1024U,
              "negative ClustersPerFileRecordSegment yields 1024 bytes");
        check(boot_result.value().cluster_size == 512U,
              "cluster size is computed from VBR");
        check(boot_result.value().mft_offset == kMftOffset,
              "MFT offset is computed from MftCluster");
    }

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "legal image analysis succeeds");
    if (!report.ok()) {
        std::cerr << "  error: " << report.error().message << " at "
                  << report.error().offset << '\n';
    }
    if (report.ok()) {
        check(report.value().records.size() == 3U,
              "all contiguous MFT records are parsed");
        const MftRecord& parsed1 = report.value().records[1];
        check(parsed1.data_streams.size() == 1U,
              "resident $DATA stream is exposed");
        check(!parsed1.data_streams[0].non_resident,
              "resident stream is marked resident");
        const MftRecord& parsed2 = report.value().records[2];
        check(parsed2.data_streams.size() == 1U,
              "nonresident $DATA stream is exposed");
        check(parsed2.data_streams[0].runs.size() == 1U,
              "nonresident stream has one run");
        if (!parsed2.data_streams[0].runs.empty()) {
            check(parsed2.data_streams[0].runs[0].lcn == 50,
                  "nonresident LCN is decoded");
            check(parsed2.data_streams[0].runs[0].cluster_count == 2U,
                  "nonresident run length is decoded");
        }
    }

    Bytes positive_image = make_image(128U, 2);
    const ntfs::Result<BootSector> positive_boot =
        ntfs::parse_boot_sector(positive_image);
    check(positive_boot.ok(), "positive record-cluster count is accepted");
    if (positive_boot.ok()) {
        check(positive_boot.value().mft_record_size == 1024U,
              "positive ClustersPerFileRecordSegment is multiplied");
    }
}

void test_boot_rejections() {
    Bytes bad_oem = make_image(32U);
    bad_oem[3] = static_cast<std::uint8_t>('X');
    const ntfs::Result<BootSector> oem_result =
        ntfs::parse_boot_sector(bad_oem);
    check(!oem_result.ok() &&
              oem_result.error().code == StatusCode::InvalidOemId,
          "invalid OEM ID is rejected");

    Bytes bad_sector = make_image(32U);
    put_u16(bad_sector, 0x0B, 500U);
    const ntfs::Result<BootSector> sector_result =
        ntfs::parse_boot_sector(bad_sector);
    check(!sector_result.ok() &&
              sector_result.error().code ==
                  StatusCode::InvalidBytesPerSector,
          "non-power-of-two sector size is rejected");

    Bytes oversized_volume = make_image(32U);
    put_u64(oversized_volume, 0x28, 64U);
    const ntfs::Result<BootSector> volume_result =
        ntfs::parse_boot_sector(oversized_volume);
    check(!volume_result.ok() &&
              volume_result.error().code == StatusCode::VolumeExceedsImage,
          "volume extending beyond the image is rejected");

    Bytes bad_mft = make_image(32U);
    put_u64(bad_mft, 0x30, 1000U);
    const ntfs::Result<BootSector> mft_result =
        ntfs::parse_boot_sector(bad_mft);
    check(!mft_result.ok() &&
              mft_result.error().code == StatusCode::InvalidMftCluster,
          "MFT start outside the volume is rejected");
}

void test_fixup_mismatch() {
    Bytes image = make_image(32U);
    const Bytes record = make_record({});
    place_record(image, 0U, record);
    image[static_cast<std::size_t>(kMftOffset + 511U)] ^= 0xFFU;

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(!report.ok(), "tampered Fixup sector tail is rejected");
    if (!report.ok()) {
        check(report.error().code == StatusCode::FixupSignatureMismatch,
              "Fixup mismatch reports the correct error");
    }
}

void test_fixup_header_violations() {
    Bytes image = make_image(32U);
    Bytes record = make_record({});
    put_u16(record, 0x04U, 0x7FCU);
    place_record(image, 0U, record);
    const ntfs::Result<AnalysisReport> out_of_bounds =
        ntfs::analyze_image(image);
    check(!out_of_bounds.ok() &&
              out_of_bounds.error().code ==
                  StatusCode::FixupOutOfBounds,
          "Fixup array outside the record is rejected");

    Bytes count_image = make_image(32U);
    Bytes count_record = make_record({});
    put_u16(count_record, 0x06U, 2U);
    place_record(count_image, 0U, count_record);
    const ntfs::Result<AnalysisReport> bad_count =
        ntfs::analyze_image(count_image);
    check(!bad_count.ok() &&
              bad_count.error().code == StatusCode::FixupCountMismatch,
          "Fixup count that misses a sector is rejected");
}

void test_malformed_attribute_length() {
    Bytes image = make_image(32U);
    Bytes record =
        make_record({resident_data(Bytes{'x'})});
    put_u32(record, 0x38U + 4U, 4U);
    place_record(image, 0U, record);

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(!report.ok(), "zero/short attribute length is rejected");
    if (!report.ok()) {
        check(report.error().code == StatusCode::AttributeLengthInvalid,
              "malformed attribute reports AttributeLengthInvalid");
    }
}

void test_missing_attribute_terminator() {
    Bytes image = make_image(32U);
    Bytes record = make_record({resident_data(Bytes{'x'})});
    const std::uint32_t first_length =
        static_cast<std::uint32_t>(record[0x3CU]) |
        (static_cast<std::uint32_t>(record[0x3DU]) << 8U) |
        (static_cast<std::uint32_t>(record[0x3EU]) << 16U) |
        (static_cast<std::uint32_t>(record[0x3FU]) << 24U);
    const std::size_t end_marker =
        0x38U + static_cast<std::size_t>(first_length);
    put_u32(record, end_marker, 0U);
    place_record(image, 0U, record);
    const ntfs::Result<AnalysisReport> report =
        ntfs::analyze_image(image);
    check(!report.ok(), "missing attribute terminator is rejected");
}

void test_runlist_decoding() {
    const std::vector<RunSpec> normal_runs = {
        {2U, 100, false},
        {1U, 50, false},
    };
    const Bytes encoded = encode_runlist(normal_runs);
    const ntfs::Result<Runlist> normal =
        ntfs::decode_runlist(ntfs::ByteView(encoded), 0U, 2U, 200U);
    check(normal.ok(), "valid runlist decodes");
    if (normal.ok()) {
        check(normal.value().runs.size() == 2U,
              "valid runlist preserves both runs");
        check(normal.value().runs[1].lcn == 50,
              "signed negative relative LCN is decoded");
        check(normal.value().cluster_count == 3U,
              "valid runlist cluster count is exact");
    }

    const Bytes negative = {0x11U, 0x01U, 0xFEU, 0x00U};
    const ntfs::Result<Runlist> negative_result =
        ntfs::decode_runlist(ntfs::ByteView(negative), 0U, 0U, 200U);
    check(!negative_result.ok() &&
              negative_result.error().code == StatusCode::RunlistNegativeLcn,
          "first-run negative LCN is rejected");

    const Bytes wide = {0x91U, 0x01U, 0x01U, 0x00U};
    const ntfs::Result<Runlist> wide_result =
        ntfs::decode_runlist(ntfs::ByteView(wide), 0U, 0U, 200U);
    check(!wide_result.ok() &&
              wide_result.error().code ==
                  StatusCode::RunlistFieldTooWide,
          "runlist field wider than 8 bytes is rejected");

    const Bytes sparse = {0x01U, 0x02U, 0x11U, 0x01U, 0x05U, 0x00U};
    const ntfs::Result<Runlist> sparse_result =
        ntfs::decode_runlist(ntfs::ByteView(sparse), 0U, 2U, 10U);
    check(sparse_result.ok(), "sparse run decodes without an LCN");
    if (sparse_result.ok()) {
        check(sparse_result.value().runs.size() == 2U,
              "sparse runlist has two runs");
        check(sparse_result.value().runs[0].sparse(),
              "first run is marked sparse");
        check(sparse_result.value().runs[1].lcn == 5,
              "run after sparse uses the prior non-sparse LCN");
    }

    Bytes huge_length = {0x18U};
    for (int index = 0; index < 8; ++index) {
        huge_length.push_back(0xFFU);
    }
    huge_length.push_back(0x00U);
    huge_length.push_back(0x00U);
    const ntfs::Result<Runlist> huge_result =
        ntfs::decode_runlist(ntfs::ByteView(huge_length), 0U);
    check(!huge_result.ok(),
          "oversized 64-bit cluster count is rejected");

    const Bytes vcn_overflow = {
        0x08U, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0x01U, 0x01U, 0x00U,
    };
    const ntfs::Result<Runlist> vcn_result =
        ntfs::decode_runlist(ntfs::ByteView(vcn_overflow), 0U);
    check(!vcn_result.ok() &&
              vcn_result.error().code ==
                  StatusCode::RunlistMathOverflow,
          "VCN accumulation overflow is rejected");

    Bytes lcn_overflow = {
        0x81U, 0x01U, 0xFEU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
        0x7FU,
        0x11U, 0x01U, 0x02U, 0x00U,
    };
    const ntfs::Result<Runlist> lcn_result =
        ntfs::decode_runlist(ntfs::ByteView(lcn_overflow),
                             std::numeric_limits<std::uint64_t>::max());
    check(!lcn_result.ok() &&
              lcn_result.error().code ==
                  StatusCode::RunlistMathOverflow,
          "signed relative LCN overflow is rejected");
}

void test_cross_linked_clusters() {
    Bytes image = make_image(160U);
    for (std::uint64_t index = 0; index < 10U; ++index) {
        place_record(image, index, make_record({}));
    }
    const Bytes record10 =
        make_record({nonresident_data({{2U, 100, false}}, 1024U)});
    const Bytes record11 =
        make_record({nonresident_data({{2U, 101, false}}, 1024U)});
    place_record(image, 10U, record10);
    place_record(image, 11U, record11);

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "cross-link image parses");
    if (!report.ok()) {
        std::cerr << "  error: " << report.error().message << " at "
                  << report.error().offset << '\n';
    }
    if (report.ok()) {
        check(report.value().cluster_overlaps.size() == 1U,
              "cross-linked cluster interval is reported");
        if (!report.value().cluster_overlaps.empty()) {
            const ntfs::ClusterOverlap& overlap =
                report.value().cluster_overlaps[0];
            check(overlap.first_mft_number == 10U,
                  "cross-link identifies the first file");
            check(overlap.second_mft_number == 11U,
                  "cross-link identifies the second file");
            check(overlap.overlap_first_lcn == 101U,
                  "cross-link reports the overlapping LCN");
            check(overlap.overlap_cluster_count == 1U,
                  "cross-link reports the overlap size");
        }
        check(report.value().has_critical_findings(),
              "cross-link is a critical finding");
    }
}

void test_same_file_cross_linked_streams() {
    Bytes image = make_image(160U);
    for (std::uint64_t index = 0; index < 3U; ++index) {
        place_record(image, index, make_record({}));
    }
    const Bytes unnamed =
        make_nonresident_attribute(ntfs::kAttributeData, "",
                                   {{2U, 100, false}}, 1024U, 2U);
    const Bytes named =
        make_nonresident_attribute(ntfs::kAttributeData, "hidden.bin",
                                   {{2U, 101, false}}, 1024U, 3U);
    place_record(image, 3U, make_record({unnamed, named}));

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "same-file stream overlap image parses");
    if (report.ok()) {
        check(report.value().cluster_overlaps.size() == 1U,
              "same-file stream overlap is detected");
        if (!report.value().cluster_overlaps.empty()) {
            check(report.value().cluster_overlaps[0].first_mft_number == 3U &&
                      report.value().cluster_overlaps[0].second_mft_number ==
                          3U,
                  "overlap keeps both stream owners on the same file");
        }
    }
}

void test_directory_cycle() {
    Bytes image = make_image(160U);
    for (std::uint64_t index = 0; index < 10U; ++index) {
        place_record(image, index, make_record({}));
    }
    place_record(
        image, 5U,
        make_record({make_file_name_attribute(5U, "root", true)}, 3U));
    const Bytes record10 =
        make_record({make_file_name_attribute(11U, "A", true)},
                    3U);
    const Bytes record11 =
        make_record({make_file_name_attribute(10U, "B", true)},
                    3U);
    place_record(image, 10U, record10);
    place_record(image, 11U, record11);

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "directory-cycle image parses");
    if (!report.ok()) {
        std::cerr << "  error: " << report.error().message << " at "
                  << report.error().offset << '\n';
    }
    if (report.ok()) {
        check(report.value().directory_cycles.size() == 1U,
              "directory parent cycle is detected");
        if (!report.value().directory_cycles.empty()) {
            const std::vector<std::uint64_t>& cycle =
                report.value().directory_cycles[0].mft_numbers;
            check(cycle.size() == 2U,
                  "two-directory cycle contains two records");
            check(cycle.size() == 2U && cycle[0] == 10U && cycle[1] == 11U,
                  "cycle preserves the exact MFT parent chain");
        }
    }
}

void test_named_alternate_data_streams() {
    Bytes image = make_image(160U);
    for (std::uint64_t index = 0; index < 3U; ++index) {
        place_record(image, index, make_record({}));
    }
    const Bytes payload_attribute =
        make_nonresident_attribute(ntfs::kAttributeData, "payload.exe",
                                   {{2U, 120, false}}, 1024U, 3U);
    const Bytes zone_attribute =
        make_resident_attribute(ntfs::kAttributeData, "Zone.Identifier",
                                Bytes{'[', 'Z', 'o', 'n', 'e', ']'}, 4U);
    const Bytes file_name_attribute =
        make_file_name_attribute(5U, "invoice.pdf", false, 5U);
    const Bytes record3 =
        make_record({file_name_attribute, payload_attribute, zone_attribute});
    place_record(image, 3U, record3);

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "ADS image parses");
    if (!report.ok()) {
        std::cerr << "  error: " << report.error().message << " at "
                  << report.error().offset << '\n';
    }
    if (report.ok()) {
        check(report.value().named_data_streams.size() == 2U,
              "both named streams are reported");
        bool found_payload = false;
        bool found_zone = false;
        for (const ntfs::NamedDataStreamFinding& finding :
             report.value().named_data_streams) {
            if (finding.stream_name == "payload.exe") {
                found_payload = true;
                check(finding.file_name == "invoice.pdf",
                      "ADS finding resolves the exact file name");
                check(finding.has_allocated_clusters,
                      "nonresident ADS exposes allocated clusters");
                check(finding.first_lcn == 120U &&
                          finding.last_lcn_inclusive == 121U,
                      "ADS exposes the exact cluster range");
                check(finding.cluster_count == 2U,
                      "ADS exposes the exact cluster count");
            }
            if (finding.stream_name == "Zone.Identifier") {
                found_zone = true;
                check(finding.zone_identifier,
                      "Zone.Identifier is classified");
                check(!finding.non_resident,
                      "resident ADS is marked resident");
            }
        }
        check(found_payload, "hidden executable ADS is present");
        check(found_zone, "Zone.Identifier ADS is present");
    }
}

void test_mft_runlist_following() {
    Bytes image = make_image(160U);
    const Bytes mft_data =
        nonresident_data({{8U, static_cast<std::int64_t>(kMftCluster),
                           false}},
                         4096U);
    const Bytes record0 = make_record({mft_data});
    const Bytes record1 =
        make_record({resident_data(Bytes{'m', 'f', 't'})});
    place_record(image, 0U, record0);
    place_record(image, 1U, record1);

    const ntfs::Result<AnalysisReport> report = ntfs::analyze_image(image);
    check(report.ok(), "MFT data-run image parses");
    if (!report.ok()) {
        std::cerr << "  error: " << report.error().message << " at "
                  << report.error().offset << '\n';
    }
    if (report.ok()) {
        check(report.value().records.size() == 2U,
              "record count comes from the $MFT data stream size and empty "
              "slots are skipped");
        check(report.value().records[1].data_streams.size() == 1U,
              "record read through the MFT runlist parses");
    }
}

}

int main() {
    test_boot_and_record_parsing();
    test_boot_rejections();
    test_fixup_mismatch();
    test_fixup_header_violations();
    test_malformed_attribute_length();
    test_missing_attribute_terminator();
    test_runlist_decoding();
    test_cross_linked_clusters();
    test_same_file_cross_linked_streams();
    test_directory_cycle();
    test_named_alternate_data_streams();
    test_mft_runlist_following();

    if (failures != 0) {
        std::cerr << failures << " test assertion(s) failed\n";
        return 1;
    }
    std::cout << "all NTFS forensics tests passed\n";
    return 0;
}
