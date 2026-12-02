#include "nfit_security/nfit.hpp"

#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

using namespace nfit_security;

namespace {

int g_check_count = 0;
int g_failure_count = 0;

#define NFIT_CHECK(condition)                                                                      \
    do {                                                                                           \
        ++g_check_count;                                                                           \
        if (!(condition)) {                                                                        \
            ++g_failure_count;                                                                     \
            std::cerr << "CHECK failed: " << #condition << " at " << __FILE__ << ':'              \
                      << __LINE__ << '\n';                                                         \
        }                                                                                          \
    } while (0)

#define NFIT_CHECK_CODE(result, code) NFIT_CHECK((result).report.has_code(IssueCode::code))

struct ByteWriter {
    std::vector<std::uint8_t> bytes;

    void u8(std::uint8_t value) { bytes.push_back(value); }

    void u16(std::uint16_t value) {
        bytes.push_back(static_cast<std::uint8_t>(value & 0xFF));
        bytes.push_back(static_cast<std::uint8_t>((value >> 8) & 0xFF));
    }

    void u16(StructureType value) { u16(static_cast<std::uint16_t>(value)); }

    void u32(std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) {
            bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
    }

    void u64(std::uint64_t value) {
        for (int shift = 0; shift < 64; shift += 8) {
            bytes.push_back(static_cast<std::uint8_t>((value >> shift) & 0xFF));
        }
    }

    void raw(const void* pointer, std::size_t count) {
        const auto* source = static_cast<const std::uint8_t*>(pointer);
        bytes.insert(bytes.end(), source, source + count);
    }

    void zeros(std::size_t count) { bytes.insert(bytes.end(), count, 0); }

    void guid(const Guid& value) { raw(value.bytes.data(), value.bytes.size()); }

    void patch_u16(std::size_t offset, std::uint16_t value) {
        bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
        bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
    }

    std::size_t size() const { return bytes.size(); }
};

struct TableBuilder {
    std::vector<std::vector<std::uint8_t>> structures;

    TableBuilder& add(std::vector<std::uint8_t> structure) {
        structures.push_back(std::move(structure));
        return *this;
    }

    std::vector<std::uint8_t> build() const {
        std::size_t structure_bytes = 0;
        for (const auto& structure : structures) structure_bytes += structure.size();
        const std::uint32_t table_length = static_cast<std::uint32_t>(kNfitHeaderSize +
                                                                      structure_bytes);

        ByteWriter header;
        header.raw("NFIT", 4);
        header.u32(table_length);
        header.u8(1);
        header.u8(0);
        header.raw("NFIT01", 6);
        header.raw("NFITTEST", 8);
        header.u32(1);
        header.raw("INTL", 4);
        header.u32(0x20261203U);
        header.u32(0);
        NFIT_CHECK(header.size() == kNfitHeaderSize);

        std::vector<std::uint8_t> table = header.bytes;
        for (const auto& structure : structures) {
            table.insert(table.end(), structure.begin(), structure.end());
        }

        std::uint8_t checksum = 0;
        for (std::uint8_t byte : table) checksum = static_cast<std::uint8_t>(checksum + byte);
        table[9] = static_cast<std::uint8_t>(0 - checksum);
        return table;
    }
};

void recompute_checksum(std::vector<std::uint8_t>& table) {
    table[9] = 0;
    std::uint8_t checksum = 0;
    for (std::uint8_t byte : table) checksum = static_cast<std::uint8_t>(checksum + byte);
    table[9] = static_cast<std::uint8_t>(0 - checksum);
}

Guid pmem_guid() {
    return *Guid::parse_canonical("66F0D379-B4F3-4074-AC43-0D3318B78CDB");
}

Guid control_guid() {
    return *Guid::parse_canonical("92F701F6-13B4-405D-910B-299367E8234C");
}

Guid virtual_disk_guid() {
    return *Guid::parse_canonical("5CEA02C9-4D07-69D3-269F-4496FBE096F9");
}

std::vector<std::uint8_t> make_spa(
    std::uint16_t index = 1, const Guid& guid = pmem_guid(),
    std::uint64_t base = 0x100000000ULL, std::uint64_t length = 0x8000000ULL,
    std::uint16_t flags = 0, std::uint32_t reserved = 0, std::uint32_t proximity = 1) {
    ByteWriter writer;
    writer.u16(StructureType::SpaRange);
    writer.u16(56);
    writer.u16(index);
    writer.u16(flags);
    writer.u32(reserved);
    writer.u32(proximity);
    writer.guid(guid);
    writer.u64(base);
    writer.u64(length);
    writer.u64(0);
    NFIT_CHECK(writer.size() == 56);
    return writer.bytes;
}

std::vector<std::uint8_t> make_interleave(
    std::uint16_t index = 1, std::uint16_t line_count = 2, std::uint32_t line_size = 256,
    const std::vector<std::uint32_t>& offsets = {0, 0x1000}) {
    ByteWriter writer;
    writer.u16(StructureType::Interleave);
    writer.u16(static_cast<std::uint16_t>(12 + offsets.size() * sizeof(std::uint32_t)));
    writer.u16(index);
    writer.u16(line_count);
    writer.u32(line_size);
    for (std::uint32_t offset : offsets) writer.u32(offset);
    return writer.bytes;
}

std::vector<std::uint8_t> make_control(
    std::uint16_t index = 1, std::uint16_t flags = 0, std::uint8_t valid_fields = 0,
    std::uint16_t manufacturing_reserved = 0,
    const std::array<std::uint8_t, 6>& tail_reserved = {0, 0, 0, 0, 0, 0}) {
    ByteWriter writer;
    writer.u16(StructureType::ControlRegion);
    writer.u16(80);
    writer.u16(index);
    writer.u16(0x8086);
    writer.u16(0x2017);
    writer.u16(1);
    writer.u16(0x8086);
    writer.u16(0x2017);
    writer.u16(1);
    writer.u8(valid_fields);
    writer.u8(0);
    writer.u16(0);
    writer.u16(manufacturing_reserved);
    writer.u32(0x76540089U);
    writer.u16(0x0301);
    writer.u16(1);
    writer.u64(0x2000);
    writer.u64(0x1000);
    writer.u64(4);
    writer.u64(0x2000);
    writer.u64(4);
    writer.u16(flags);
    for (std::uint8_t byte : tail_reserved) writer.u8(byte);
    NFIT_CHECK(writer.size() == 80);
    return writer.bytes;
}

std::vector<std::uint8_t> make_mapping(
    std::uint16_t spa_index = 1, std::uint16_t control_index = 1,
    std::uint16_t interleave_index = 1, std::uint16_t ways = 2,
    std::uint32_t device_handle = 0, std::uint64_t region_size = 0x4000000ULL,
    std::uint64_t region_offset = 0, std::uint16_t state_flags = 0,
    std::uint16_t reserved = 0) {
    ByteWriter writer;
    writer.u16(StructureType::RegionMapping);
    writer.u16(48);
    writer.u32(device_handle);
    writer.u16(0);
    writer.u16(0);
    writer.u16(spa_index);
    writer.u16(control_index);
    writer.u64(region_size);
    writer.u64(region_offset);
    writer.u64(0x08000000ULL);
    writer.u16(interleave_index);
    writer.u16(ways);
    writer.u16(state_flags);
    writer.u16(reserved);
    NFIT_CHECK(writer.size() == 48);
    return writer.bytes;
}

std::vector<std::uint8_t> make_flush(
    std::uint32_t device_handle = 0,
    const std::vector<std::uint64_t>& addresses = {0xFE000000ULL},
    const std::array<std::uint8_t, 6>& reserved = {0, 0, 0, 0, 0, 0}) {
    ByteWriter writer;
    writer.u16(StructureType::FlushHint);
    writer.u16(static_cast<std::uint16_t>(16 + addresses.size() * sizeof(std::uint64_t)));
    writer.u32(device_handle);
    writer.u16(static_cast<std::uint16_t>(addresses.size()));
    for (std::uint8_t byte : reserved) writer.u8(byte);
    for (std::uint64_t address : addresses) writer.u64(address);
    return writer.bytes;
}

std::vector<std::uint8_t> build_legal_table() {
    TableBuilder builder;
    builder.add(make_spa());
    builder.add(make_interleave());
    builder.add(make_control(1));
    builder.add(make_control(2));
    builder.add(make_mapping(1, 1, 1, 2, 0, 0x4000000ULL));
    builder.add(make_mapping(1, 2, 1, 2, 0x10, 0x4000000ULL));
    builder.add(make_flush(0, {0xFE000000ULL}));
    builder.add(make_flush(0x10, {0xFE001000ULL}));
    return builder.build();
}

ValidationOptions host_options() {
    ValidationOptions options;
    options.host_reserved_ranges.push_back({0x00000000ULL, 0x00100000ULL, "legacy E820 RAM"});
    options.host_reserved_ranges.push_back(
        {0xE0000000ULL, 0x20000000ULL, "MMIO and firmware reserved"});
    return options;
}

void expect_ok(const NfitParseResult& result) {
    NFIT_CHECK(result.ok);
    if (!result.ok) std::cerr << result.report.to_string();
}

void test_legal_multichannel_table() {
    const std::vector<std::uint8_t> table = build_legal_table();
    const NfitParseResult result = parse_nfit(table, host_options());
    expect_ok(result);

    NFIT_CHECK(result.table.spa_ranges.size() == 1);
    NFIT_CHECK(result.table.interleaves.size() == 1);
    NFIT_CHECK(result.table.control_regions.size() == 2);
    NFIT_CHECK(result.table.region_mappings.size() == 2);
    NFIT_CHECK(result.table.flush_hints.size() == 2);

    const SpaRange* spa = result.table.find_spa(1);
    NFIT_CHECK(spa != nullptr);
    if (spa != nullptr) {
        NFIT_CHECK(spa->base == 0x100000000ULL);
        NFIT_CHECK(spa->length == 0x8000000ULL);
        NFIT_CHECK(spa->address_guid.canonical_string() ==
                   "66F0D379-B4F3-4074-AC43-0D3318B78CDB");
        NFIT_CHECK(classify_guid(spa->address_guid) ==
                    GuidCategory::ByteAddressablePersistentMemory);
    }

    const Interleave* interleave = result.table.find_interleave(1);
    NFIT_CHECK(interleave != nullptr);
    if (interleave != nullptr) {
        NFIT_CHECK(interleave->line_count == 2);
        NFIT_CHECK(interleave->line_size == 256);
        NFIT_CHECK(interleave->offsets.size() == 2);
        NFIT_CHECK(interleave->offsets[0] == 0);
        NFIT_CHECK(interleave->offsets[1] == 0x1000);
        NFIT_CHECK(interleave->line_span == 512);
    }

    NFIT_CHECK(result.table.find_control_region(1) != nullptr);
    NFIT_CHECK(result.table.find_control_region(2) != nullptr);
    NFIT_CHECK(result.table.mappings_for_spa(1).size() == 2);
    NFIT_CHECK(result.table.flush_hints_for_device(0).size() == 1);
    NFIT_CHECK(result.table.flush_hints_for_device(0x10).size() == 1);

    NFIT_CHECK(result.table.ranges_containing(0x100001000ULL).size() == 1);
    NFIT_CHECK(result.table.ranges_containing(0x107FFFFFFULL).size() == 1);
    NFIT_CHECK(result.table.ranges_containing(0x108000000ULL).empty());
}

void test_header_checksum_signature_and_truncation() {
    const std::vector<std::uint8_t> legal = build_legal_table();

    std::vector<std::uint8_t> bad_signature = legal;
    bad_signature[0] = 'X';
    const NfitParseResult signature_result = parse_nfit(bad_signature);
    NFIT_CHECK_CODE(signature_result, BadSignature);

    std::vector<std::uint8_t> bad_checksum = legal;
    bad_checksum[40 + 32] ^= 0x01;
    const NfitParseResult checksum_result = parse_nfit(bad_checksum);
    NFIT_CHECK_CODE(checksum_result, BadChecksum);

    std::vector<std::uint8_t> bad_reserved_header = legal;
    ByteWriter reserved_patch;
    reserved_patch.u32(1);
    std::copy(reserved_patch.bytes.begin(), reserved_patch.bytes.end(),
              bad_reserved_header.begin() + 36);
    recompute_checksum(bad_reserved_header);
    const NfitParseResult reserved_result = parse_nfit(bad_reserved_header);
    NFIT_CHECK_CODE(reserved_result, NfitReservedNonZero);
    NFIT_CHECK(!reserved_result.report.has_code(IssueCode::BadChecksum));

    const std::vector<std::uint8_t> too_short(legal.begin(), legal.begin() + 20);
    NFIT_CHECK_CODE(parse_nfit(too_short), BufferTooSmall);
    NFIT_CHECK_CODE(parse_nfit(nullptr, 0), BufferTooSmall);

    std::vector<std::uint8_t> beyond_buffer(legal.begin(), legal.end() - 12);
    NFIT_CHECK_CODE(parse_nfit(beyond_buffer), TableLengthExceedsBuffer);

    ByteWriter truncated_spa;
    truncated_spa.u16(0);
    truncated_spa.u16(56);
    truncated_spa.u16(1);
    truncated_spa.u16(0);
    truncated_spa.u32(0);
    truncated_spa.u32(1);
    truncated_spa.zeros(16);
    truncated_spa.u64(0x100000000ULL);
    truncated_spa.u64(0x8000000ULL);
    NFIT_CHECK(truncated_spa.size() == 48);
    const std::vector<std::uint8_t> truncated_table = TableBuilder().add(truncated_spa.bytes).build();
    NFIT_CHECK_CODE(parse_nfit(truncated_table), StructureLengthOutOfBounds);
}

void test_guid_allowlist_index_policy() {
    Guid unknown;
    unknown.bytes = {0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
                     0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10};
    const NfitParseResult unknown_guid = parse_nfit(TableBuilder().add(make_spa(1, unknown)).build());
    NFIT_CHECK_CODE(unknown_guid, UnknownAddressGuid);

    const NfitParseResult zero_pmem = parse_nfit(TableBuilder().add(make_spa(0, pmem_guid())).build());
    NFIT_CHECK_CODE(zero_pmem, ZeroSpaIndex);

    const std::vector<std::uint8_t> duplicate_table =
        TableBuilder()
            .add(make_spa(1, pmem_guid(), 0x100000000ULL, 0x10000000ULL))
            .add(make_spa(1, pmem_guid(), 0x110000000ULL, 0x10000000ULL))
            .build();
    NFIT_CHECK_CODE(parse_nfit(duplicate_table), DuplicateSpaIndex);

    const NfitParseResult virtual_zero =
        parse_nfit(TableBuilder().add(make_spa(0, virtual_disk_guid(), 0x200000000ULL,
                                               0x10000000ULL)).build());
    expect_ok(virtual_zero);

    const NfitParseResult control_guid_table =
        parse_nfit(TableBuilder().add(make_spa(1, control_guid(), 0x300000000ULL,
                                               0x10000000ULL)).build());
    expect_ok(control_guid_table);
}

void test_spa_geometry_and_host_reserved_conflict() {
    const std::vector<std::uint8_t> overlap_table =
        TableBuilder()
            .add(make_spa(1, pmem_guid(), 0x100000000ULL, 0x8000000ULL))
            .add(make_spa(2, pmem_guid(), 0x101000000ULL, 0x8000000ULL))
            .build();
    NFIT_CHECK_CODE(parse_nfit(overlap_table), SpaRangesOverlap);

    const NfitParseResult unaligned =
        parse_nfit(TableBuilder().add(make_spa(1, pmem_guid(), 0x100000100ULL,
                                               0x8000000ULL)).build());
    NFIT_CHECK_CODE(unaligned, RangeNotPageAligned);

    const NfitParseResult wrap =
        parse_nfit(TableBuilder().add(make_spa(1, pmem_guid(), 0xFFFFFFFFFFFFF000ULL,
                                               0x2000ULL)).build());
    NFIT_CHECK_CODE(wrap, AddressWrap);

    ValidationOptions conflict_options;
    conflict_options.host_reserved_ranges.push_back(
        {0x100000000ULL + 0x100000, 0x1000, "MMIO hole inside SPA"});
    const NfitParseResult conflict =
        parse_nfit(TableBuilder().add(make_spa()).build(), conflict_options);
    NFIT_CHECK_CODE(conflict, HostReservedConflict);

    ValidationOptions invalid_host_options;
    invalid_host_options.host_reserved_ranges.push_back(
        {std::numeric_limits<std::uint64_t>::max() - 10, 100, "wrapping host range"});
    const NfitParseResult invalid_host =
        parse_nfit(TableBuilder().add(make_spa()).build(), invalid_host_options);
    NFIT_CHECK_CODE(invalid_host, HostRangeInvalid);
}

void test_cross_reference_integrity() {
    const std::vector<std::uint8_t> dangling_all =
        TableBuilder()
            .add(make_interleave(1, 2, 256, {0, 0x1000}))
            .add(make_control(1))
            .add(make_mapping(99, 98, 97, 2, 0, 0x4000000ULL))
            .build();
    const NfitParseResult dangling_result = parse_nfit(dangling_all);
    NFIT_CHECK_CODE(dangling_result, DanglingSpaReference);
    NFIT_CHECK_CODE(dangling_result, DanglingInterleaveReference);
    NFIT_CHECK_CODE(dangling_result, DanglingControlReference);

    const std::vector<std::uint8_t> dangling_spa =
        TableBuilder()
            .add(make_interleave(1))
            .add(make_control(1))
            .add(make_mapping(99, 1, 1, 2))
            .build();
    const NfitParseResult dangling_spa_result = parse_nfit(dangling_spa);
    NFIT_CHECK_CODE(dangling_spa_result, DanglingSpaReference);
    NFIT_CHECK(!dangling_spa_result.report.has_code(IssueCode::DanglingInterleaveReference));
    NFIT_CHECK(!dangling_spa_result.report.has_code(IssueCode::DanglingControlReference));

    const std::vector<std::uint8_t> ways_mismatch =
        TableBuilder()
            .add(make_spa(1, pmem_guid(), 0x100000000ULL, 0x10000000ULL))
            .add(make_interleave(1, 4, 256, {0, 0x100, 0x200, 0x300}))
            .add(make_control(1))
            .add(make_mapping(1, 1, 1, 2, 0, 0x4000000ULL))
            .build();
    NFIT_CHECK_CODE(parse_nfit(ways_mismatch), InterleaveWaysMismatch);

    const std::vector<std::uint8_t> mapping_too_large =
        TableBuilder()
            .add(make_spa(1, pmem_guid(), 0x100000000ULL, 0x10000ULL))
            .add(make_interleave(1))
            .add(make_control(1))
            .add(make_mapping(1, 1, 1, 2, 0, 0x20000ULL))
            .build();
    NFIT_CHECK_CODE(parse_nfit(mapping_too_large), MappingExceedsSpa);

    const std::vector<std::uint8_t> mapping_offset_wrap =
        TableBuilder()
            .add(make_spa(1, pmem_guid(), 0x100000000ULL, 0x100000000ULL))
            .add(make_interleave(1))
            .add(make_control(1))
            .add(make_mapping(1, 1, 1, 2, 0, 100,
                              std::numeric_limits<std::uint64_t>::max() - 10))
            .build();
    NFIT_CHECK_CODE(parse_nfit(mapping_offset_wrap), MappingOffsetOverflow);

    const std::vector<std::uint8_t> duplicate_control =
        TableBuilder().add(make_control(1)).add(make_control(1)).build();
    NFIT_CHECK_CODE(parse_nfit(duplicate_control), DuplicateStructureIndex);
}

void test_interleave_array_bounds_and_checked_math() {
    ByteWriter writer;
    writer.u16(StructureType::Interleave);
    const std::size_t length_offset = writer.size();
    writer.u16(0);
    writer.u16(1);
    writer.u16(16);
    writer.u32(256);
    writer.u32(0);
    writer.u32(0x1000);
    writer.patch_u16(length_offset, static_cast<std::uint16_t>(writer.size()));
    NFIT_CHECK(writer.size() == 20);

    const std::vector<std::uint8_t> table = TableBuilder().add(writer.bytes).build();
    NFIT_CHECK_CODE(parse_nfit(table), InterleaveArrayOutOfBounds);

    std::uint64_t product = 0;
    NFIT_CHECK(checked_mul_u64(3, 4, product) && product == 12);
    NFIT_CHECK(!checked_mul_u64(std::numeric_limits<std::uint64_t>::max(), 2, product));
    NFIT_CHECK(checked_add_u64(1, 2, product) && product == 3);
    NFIT_CHECK(!checked_add_u64(std::numeric_limits<std::uint64_t>::max(), 1, product));

    ByteWriter max_product;
    max_product.u16(StructureType::Interleave);
    max_product.u16(12);
    max_product.u16(1);
    max_product.u16(0xFFFF);
    max_product.u32(0xFFFFFFFFU);
    const std::vector<std::uint8_t> max_table = TableBuilder().add(max_product.bytes).build();
    const NfitParseResult max_result = parse_nfit(max_table);
    NFIT_CHECK_CODE(max_result, InterleaveArrayOutOfBounds);
    NFIT_CHECK(!max_result.report.has_code(IssueCode::InterleaveProductOverflow));
}

void test_reserved_and_undefined_flags_rejected() {
    std::vector<std::uint8_t> spa_reserved = TableBuilder().add(make_spa(1, pmem_guid(),
                                                                          0x100000000ULL,
                                                                          0x8000000ULL, 0, 1))
                                                .build();
    recompute_checksum(spa_reserved);
    NFIT_CHECK_CODE(parse_nfit(spa_reserved), ReservedFieldNonZero);

    NFIT_CHECK_CODE(parse_nfit(TableBuilder().add(make_spa(1, pmem_guid(), 0x100000000ULL,
                                                           0x8000000ULL, 0x0008)).build()),
                    UndefinedFlags);

    const std::vector<std::uint8_t> mapping_reserved =
        TableBuilder()
            .add(make_spa())
            .add(make_interleave())
            .add(make_control(1))
            .add(make_mapping(1, 1, 1, 2, 0, 0x4000000ULL, 0, 0, 1))
            .build();
    NFIT_CHECK_CODE(parse_nfit(mapping_reserved), ReservedFieldNonZero);

    const std::vector<std::uint8_t> mapping_flags =
        TableBuilder()
            .add(make_spa())
            .add(make_interleave())
            .add(make_control(1))
            .add(make_mapping(1, 1, 1, 2, 0, 0x4000000ULL, 0, 0x0100))
            .build();
    NFIT_CHECK_CODE(parse_nfit(mapping_flags), UndefinedFlags);

    const std::array<std::uint8_t, 6> bad_tail{1, 0, 0, 0, 0, 0};
    NFIT_CHECK_CODE(parse_nfit(TableBuilder().add(make_control(1, 0, 0, 0, bad_tail)).build()),
                    ReservedFieldNonZero);
    NFIT_CHECK_CODE(parse_nfit(TableBuilder().add(make_control(1, 0x0002)).build()),
                    UndefinedFlags);
    NFIT_CHECK_CODE(parse_nfit(TableBuilder().add(make_control(1, 0, 0x02)).build()),
                    UndefinedFlags);

    const std::array<std::uint8_t, 6> bad_flush_reserved{0, 1, 0, 0, 0, 0};
    NFIT_CHECK_CODE(parse_nfit(TableBuilder().add(make_flush(0, {0xFE000000ULL},
                                                               bad_flush_reserved)).build()),
                    ReservedFieldNonZero);
}

void test_unknown_structure_policy() {
    ByteWriter unknown;
    unknown.u16(99);
    unknown.u16(8);
    unknown.u32(0);
    const std::vector<std::uint8_t> table = TableBuilder().add(unknown.bytes).build();
    const NfitParseResult default_result = parse_nfit(table);
    NFIT_CHECK(default_result.ok);

    ValidationOptions strict_options;
    strict_options.reject_unknown_structures = true;
    NFIT_CHECK_CODE(parse_nfit(table, strict_options), UnknownStructureRejected);
}

struct TestCase {
    const char* name;
    void (*function)();
};

} // namespace

int main() {
    const std::vector<TestCase> tests = {
        {"legal multi-channel NFIT and region queries", test_legal_multichannel_table},
        {"header checksum signature and truncation", test_header_checksum_signature_and_truncation},
        {"GUID allowlist and SPA index policy", test_guid_allowlist_index_policy},
        {"SPA alignment wrap overlap and E820 conflict", test_spa_geometry_and_host_reserved_conflict},
        {"cross-reference integrity", test_cross_reference_integrity},
        {"interleave array bounds and checked arithmetic", test_interleave_array_bounds_and_checked_math},
        {"reserved fields and undefined flags", test_reserved_and_undefined_flags_rejected},
        {"unknown structure policy", test_unknown_structure_policy},
    };

    int failed_tests = 0;
    for (const TestCase& test : tests) {
        const int failures_before = g_failure_count;
        std::cout << "[ RUN      ] " << test.name << '\n';
        test.function();
        if (g_failure_count == failures_before) {
            std::cout << "[       OK ] " << test.name << '\n';
        } else {
            ++failed_tests;
            std::cout << "[  FAILED  ] " << test.name << '\n';
        }
    }

    std::cout << "\n" << g_check_count << " assertions, " << g_failure_count
              << " failed assertions, " << failed_tests << " failed test groups\n";
    return g_failure_count == 0 ? 0 : 1;
}
