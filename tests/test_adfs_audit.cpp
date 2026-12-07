#include <adfs/audit.hpp>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_check_failures = 0;

#define CHECK(condition)                                                                          \
    do {                                                                                         \
        if (!(condition)) {                                                                      \
            std::cerr << "CHECK failed at " << __FILE__ << ':' << __LINE__ << ": " #condition     \
                      << '\n';                                                                   \
            ++g_check_failures;                                                                  \
        }                                                                                        \
    } while (0)

#define CHECK_EQ(actual, expected)                                                               \
    do {                                                                                         \
        auto check_actual = (actual);                                                            \
        auto check_expected = (expected);                                                        \
        if (!(check_actual == check_expected)) {                                                 \
            std::cerr << "CHECK_EQ failed at " << __FILE__ << ':' << __LINE__ << ": " #actual    \
                      << "=" << check_actual << " expected " << check_expected << '\n';          \
            ++g_check_failures;                                                                  \
        }                                                                                        \
    } while (0)

constexpr std::size_t kImageSize = 256u * 1024u;
constexpr std::uint64_t kChildDirectoryOffset = 0x00000400;
constexpr std::uint64_t kRootDirectoryOffset = 0x0000D000;
constexpr std::uint64_t kLoopDirectoryOffset = 0x00010000;

void put16(std::vector<std::uint8_t>& image, std::size_t offset, std::uint16_t value) {
    image[offset + 0] = static_cast<std::uint8_t>(value & 0xFFu);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
}

void put24(std::vector<std::uint8_t>& image, std::size_t offset, std::uint32_t value) {
    image[offset + 0] = static_cast<std::uint8_t>(value & 0xFFu);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    image[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
}

void put32(std::vector<std::uint8_t>& image, std::size_t offset, std::uint32_t value) {
    image[offset + 0] = static_cast<std::uint8_t>(value & 0xFFu);
    image[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    image[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    image[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
}

void copy_fixed(std::vector<std::uint8_t>& image,
                std::size_t offset,
                const std::string& value,
                std::size_t length) {
    for (std::size_t index = 0; index < length; ++index) {
        image[offset + index] =
            index < value.size() ? static_cast<std::uint8_t>(value[index]) : 0;
    }
}

struct EntrySpec {
    std::string name;
    std::uint8_t attributes = 0;
    std::uint32_t indirect = 0;
    std::uint32_t length = 0;
};

struct Fixture {
    std::vector<std::uint8_t> image;
    adfs::DiscRecord record;
    adfs::Layout layout;

    Fixture() : image(kImageSize, 0) {
        record = adfs::DiscRecord{};
        record.log2_secsize = 9;
        record.secspertrack = 16;
        record.heads = 2;
        record.density = 2;
        record.idlen = 12;
        record.log2_bpmb = 9;
        record.nzones = 2;
        record.zone_spare = 4000;
        record.root = 0x00000209u;
        record.disc_id = 0x1234;
        record.root_size = adfs::kDirectorySize;
        std::array<char, 10> name{'A', 'D', 'F', 'S', '-', 'T', 'E', 'S', 'T', 0};
        record.disc_name = name;
        layout = adfs::make_layout(record);
        record.disc_size = static_cast<std::uint32_t>(
            record.nzones * layout.zone_byte_span);
        write_record();
        recompute_boot();
    }

    void write_record() {
        const std::size_t p = adfs::kBootBlockOffset + adfs::kDiscRecordOffsetInBoot;
        image[p + 0] = record.log2_secsize;
        image[p + 1] = record.secspertrack;
        image[p + 2] = record.heads;
        image[p + 3] = record.density;
        image[p + 4] = record.idlen;
        image[p + 5] = record.log2_bpmb;
        image[p + 6] = record.skew;
        image[p + 7] = record.bootoption;
        image[p + 8] = record.lowsector;
        image[p + 9] = record.nzones;
        put16(image, p + 10, record.zone_spare);
        put32(image, p + 12, record.root);
        put32(image, p + 16, record.disc_size);
        put16(image, p + 20, record.disc_id);
        std::copy(record.disc_name.begin(), record.disc_name.end(), image.begin() + p + 22);
        put32(image, p + 32, record.disc_type);
        put32(image, p + 36, record.disc_size_high);
        image[p + 40] = record.log2_share_size & 0x0F;
        image[p + 41] = record.flags_byte_41;
        image[p + 42] = record.nzones_high;
        put32(image, p + 43, record.format_version);
        put32(image, p + 47, record.root_size);
    }

    void recompute_boot() {
        std::uint8_t* boot = image.data() + adfs::kBootBlockOffset;
        boot[adfs::kBootBlockSize - 1] = adfs::boot_checksum(boot);
    }

    std::size_t zone_offset(std::uint32_t zone) const {
        return static_cast<std::size_t>(layout.map_region_offset) +
               static_cast<std::size_t>(zone) * layout.sector_size;
    }

    std::uint32_t write_fragment(std::uint32_t zone,
                                  std::uint32_t start_bit,
                                  std::uint32_t fragment_id,
                                  std::uint32_t length_bits) {
        std::uint8_t* block = image.data() + zone_offset(zone);
        for (std::uint32_t bit = 0; bit < record.idlen; ++bit) {
            if ((fragment_id >> bit) & 1u) {
                const std::uint32_t absolute = start_bit + bit;
                block[absolute >> 3] |= static_cast<std::uint8_t>(1u << (absolute & 7u));
            }
        }
        const std::uint32_t terminator = start_bit + length_bits - 1;
        block[terminator >> 3] |= static_cast<std::uint8_t>(1u << (terminator & 7u));
        return start_bit + length_bits;
    }

    void write_zone_header(std::uint32_t zone, std::uint16_t free_link, std::uint8_t cross) {
        std::uint8_t* block = image.data() + zone_offset(zone);
        put16(image, zone_offset(zone) + 1, static_cast<std::uint16_t>(free_link & 0x7FFFu));
        block[3] = cross;
        block[0] = adfs::zone_checksum(block, layout.sector_size);
    }

    void recompute_zone_check(std::uint32_t zone) {
        std::uint8_t* block = image.data() + zone_offset(zone);
        block[0] = adfs::zone_checksum(block, layout.sector_size);
    }

    void write_directory(std::uint64_t offset,
                         const std::string& magic,
                         std::uint8_t sequence,
                         std::uint32_t parent_indirect,
                         const std::string& title,
                         const std::string& directory_name,
                         const std::vector<EntrySpec>& entries) {
        std::fill_n(image.begin() + static_cast<std::ptrdiff_t>(offset),
                    adfs::kDirectorySize, 0);
        std::uint8_t* directory = image.data() + offset;
        directory[0] = sequence;
        std::copy(magic.begin(), magic.end(), directory + 1);

        std::uint8_t* tail = directory + (adfs::kDirectorySize - adfs::kDirectoryTailSize);
        put24(image, static_cast<std::size_t>(offset) + (2007 + 3), parent_indirect);
        copy_fixed(image, static_cast<std::size_t>(offset) + 2007 + 6, title, 19);
        copy_fixed(image, static_cast<std::size_t>(offset) + 2007 + 25, directory_name, 10);
        tail[35] = sequence;
        std::copy(magic.begin(), magic.end(), tail + 36);

        for (std::size_t index = 0; index < entries.size(); ++index) {
            const std::size_t entry_offset =
                adfs::kDirectoryHeaderSize + index * adfs::kDirectoryEntrySize;
            const EntrySpec& entry = entries[index];
            copy_fixed(image, static_cast<std::size_t>(offset) + entry_offset,
                       entry.name, 10);
            put32(image, static_cast<std::size_t>(offset) + entry_offset + 10, 0);
            put32(image, static_cast<std::size_t>(offset) + entry_offset + 14, 0);
            put32(image, static_cast<std::size_t>(offset) + entry_offset + 18,
                  entry.length);
            put24(image, static_cast<std::size_t>(offset) + entry_offset + 22,
                  entry.indirect);
            image[static_cast<std::size_t>(offset) + entry_offset + 25] = entry.attributes;
        }

        const auto checksum = adfs::directory_checksum(directory, adfs::kDirectorySize);
        CHECK(checksum.has_value());
        tail[40] = checksum.value_or(0);
    }

    void recompute_directory_checksum(std::uint64_t offset) {
        const auto checksum =
            adfs::directory_checksum(image.data() + offset, adfs::kDirectorySize);
        CHECK(checksum.has_value());
        image[offset + adfs::kDirectorySize - 1] = checksum.value_or(0);
    }

    adfs::AuditResult audit() const {
        return adfs::audit_image(image);
    }
};

Fixture make_valid_fixture() {
    Fixture fixture;

    std::uint32_t bit = adfs::kZoneHeaderSize * 8;
    bit = fixture.write_fragment(0, bit, 3, 16);
    bit = fixture.write_fragment(0, bit, 4, 16);
    bit = fixture.write_fragment(0, bit, 1, 16);
    bit = fixture.write_fragment(0, bit, 6, 16);
    fixture.write_zone_header(0, 0, 0xA5);

    bit = adfs::kZoneHeaderSize * 8;
    bit = fixture.write_fragment(1, bit, 2, 32);
    bit = fixture.write_fragment(1, bit, 5, 16);
    bit = fixture.write_fragment(1, bit, 7, 16);
    fixture.write_zone_header(1, 0, 0x5A);

    const char file_data[] = "ADFS test file data";
    std::memcpy(fixture.image.data() + 0x2000, file_data, sizeof(file_data) - 1);
    std::memcpy(fixture.image.data() + 0x6000, file_data, sizeof(file_data) - 1);
    std::memcpy(fixture.image.data() + 0x12000, file_data, sizeof(file_data) - 1);

    fixture.write_directory(kChildDirectoryOffset, "Hugo", 1, 0x00000209u,
                            "CHILD TITLE", "CHILD",
                            {EntrySpec{"MEMO.TXT", 0x00, 0x000601u, 64}});
    fixture.write_directory(kRootDirectoryOffset, "Hugo", 1, 0x00000209u,
                            "ROOT TITLE", "$",
                            {EntrySpec{"CHILD", 0x08, 0x000303u, adfs::kDirectorySize},
                             EntrySpec{"FILE.TXT", 0x00, 0x000401u, 128},
                             EntrySpec{"LOOP", 0x08, 0x000501u, adfs::kDirectorySize}});
    fixture.write_directory(kLoopDirectoryOffset, "Nick", 1, 0x00000209u,
                            "LOOP TITLE", "LOOP",
                            {EntrySpec{"LOOP.TXT", 0x00, 0x000701u, 64}});
    return fixture;
}

void print_defects(const adfs::AuditResult& result) {
    for (const adfs::Defect& defect : result.defects) {
        std::cerr << "  defect " << defect.code_name << " zone=" << defect.zone
                  << " fragment=" << defect.fragment << " offset=0x" << std::hex
                  << defect.offset << std::dec << " path='" << defect.path
                  << "' message=" << defect.message << '\n';
    }
}

void test_valid_fixture_is_clean() {
    Fixture fixture = make_valid_fixture();
    adfs::AuditResult result = fixture.audit();
    if (!result.clean()) {
        std::cerr << "Valid fixture unexpectedly produced defects:\n";
        print_defects(result);
    }
    CHECK(result.clean());
    CHECK_EQ(result.zones.size(), static_cast<std::size_t>(2));
    CHECK_EQ(result.fragments.size(), static_cast<std::size_t>(7));
    CHECK_EQ(result.directories.size(), static_cast<std::size_t>(3));
    CHECK_EQ(result.layout.map_region_offset, static_cast<std::uint64_t>(0xC000));
    CHECK_EQ(result.layout.zone_bit_capacity, static_cast<std::uint32_t>(96));
    CHECK(result.count(adfs::DefectCode::DirectoryMagicMismatch) == 0);
}

void test_boot_checksum_tamper_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t name_offset =
        adfs::kBootBlockOffset + adfs::kDiscRecordOffsetInBoot + 22;
    fixture.image[name_offset] ^= 0x01;

    adfs::AuditResult result = fixture.audit();
    CHECK(result.has(adfs::DefectCode::BootChecksumMismatch));
    CHECK(result.record.disc_name[0] != 'A');
}

void test_zone_checksum_tamper_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t zone0 = fixture.zone_offset(0);
    fixture.image[zone0 + 123] ^= 0x01;

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::ZoneChecksumMismatch)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::ZoneChecksumMismatch));
    const auto& defect = *std::find_if(
        result.defects.begin(), result.defects.end(),
        [](const adfs::Defect& d) { return d.code == adfs::DefectCode::ZoneChecksumMismatch; });
    CHECK_EQ(defect.zone, 0u);
    CHECK(!result.has(adfs::DefectCode::CrossCheckMismatch));
}

void test_cross_check_mismatch_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t zone1 = fixture.zone_offset(1);
    fixture.image[zone1 + 3] = 0x00;
    fixture.recompute_zone_check(1);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::CrossCheckMismatch)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::CrossCheckMismatch));
    CHECK(!result.has(adfs::DefectCode::ZoneChecksumMismatch));
}

void test_bit_level_free_link_cycle_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t zone0 = fixture.zone_offset(0);

    put16(fixture.image, zone0 + 1, 24);
    fixture.image[zone0 + 4] = 0x00;
    fixture.image[zone0 + 5] &= 0xF0;
    fixture.recompute_zone_check(0);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::FreeLinkCycle)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::FreeLinkCycle));
}

void test_free_link_out_of_zone_boundary_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t zone0 = fixture.zone_offset(0);
    put16(fixture.image, zone0 + 1, 0x7FFF);
    fixture.recompute_zone_check(0);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::FreeLinkOutOfBounds)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::FreeLinkOutOfBounds));
}

void test_missing_terminator_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t zone0 = fixture.zone_offset(0);
    fixture.image[zone0 + 4] = 0x00;
    fixture.image[zone0 + 5] &= 0x0F;
    for (std::size_t byte = 6; byte < adfs::kDirectorySize - 1536; ++byte) {
        fixture.image[zone0 + byte] = 0;
    }
    fixture.recompute_zone_check(0);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::FragmentTerminatorMissing)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::FragmentTerminatorMissing));
}

void test_fragment_alias_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kRootDirectoryOffset + adfs::kDirectoryHeaderSize + 3 * adfs::kDirectoryEntrySize;
    copy_fixed(fixture.image, entry_offset, "ALIAS1", 10);
    put32(fixture.image, entry_offset + 18, 128);
    put24(fixture.image, entry_offset + 22, 0x000401u);
    fixture.image[entry_offset + 25] = 0x00;
    fixture.recompute_directory_checksum(kRootDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::AllocationAlias)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::AllocationAlias));
    CHECK(result.count(adfs::DefectCode::AllocationAlias) >= 1);
}

void test_overlapping_fragment_intervals_are_aliases() {
    std::vector<adfs::FragmentRecord> fragments(2);
    fragments[0].zone = 0;
    fragments[0].id = 3;
    fragments[0].terminator_found = true;
    fragments[0].physical_start = 0x1000;
    fragments[0].physical_end = 0x3000;
    fragments[1].zone = 0;
    fragments[1].id = 4;
    fragments[1].terminator_found = true;
    fragments[1].physical_start = 0x2000;
    fragments[1].physical_end = 0x4000;

    const std::vector<adfs::Defect> aliases = adfs::detect_fragment_aliases(fragments);
    CHECK_EQ(aliases.size(), static_cast<std::size_t>(1));
    CHECK(aliases.front().code == adfs::DefectCode::AllocationAlias);
    CHECK_EQ(aliases.front().fragment, 3u);
}

void test_double_magic_mismatch_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t end_magic_offset =
        kRootDirectoryOffset + (adfs::kDirectorySize - adfs::kDirectoryTailSize) + 36;
    std::copy_n("Nick", 4, fixture.image.begin() + end_magic_offset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::DirectoryMagicMismatch)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::DirectoryMagicMismatch));
    CHECK(!result.has(adfs::DefectCode::DirectoryChecksumMismatch));
}

void test_directory_cycle_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kChildDirectoryOffset + adfs::kDirectoryHeaderSize + adfs::kDirectoryEntrySize;
    copy_fixed(fixture.image, entry_offset, "BACK", 10);
    put24(fixture.image, entry_offset + 22, 0x00000209u);
    fixture.image[entry_offset + 25] = 0x08;
    fixture.recompute_directory_checksum(kChildDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::DirectoryCycle)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::DirectoryCycle));
}

void test_filename_slash_separator_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kRootDirectoryOffset + adfs::kDirectoryHeaderSize + adfs::kDirectoryEntrySize;
    copy_fixed(fixture.image, entry_offset, "EVIL/DATA", 10);
    fixture.recompute_directory_checksum(kRootDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::FilenameIllegalSeparator)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::FilenameIllegalSeparator));
}

void test_filename_backslash_separator_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kRootDirectoryOffset + adfs::kDirectoryHeaderSize + adfs::kDirectoryEntrySize;
    copy_fixed(fixture.image, entry_offset, "EVIL\\DATA", 10);
    fixture.recompute_directory_checksum(kRootDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    CHECK(result.has(adfs::DefectCode::FilenameIllegalSeparator));
}

void test_unallocated_indirect_address_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kRootDirectoryOffset + adfs::kDirectoryHeaderSize + adfs::kDirectoryEntrySize;
    put24(fixture.image, entry_offset + 22, 0x002A01u);
    fixture.recompute_directory_checksum(kRootDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::IndirectAddressUnallocated)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::IndirectAddressUnallocated));
}

void test_bad_block_indirect_address_detected() {
    Fixture fixture = make_valid_fixture();
    const std::size_t entry_offset =
        kRootDirectoryOffset + adfs::kDirectoryHeaderSize + adfs::kDirectoryEntrySize;
    put24(fixture.image, entry_offset + 22, 0x000101u);
    fixture.recompute_directory_checksum(kRootDirectoryOffset);

    adfs::AuditResult result = fixture.audit();
    if (!result.has(adfs::DefectCode::IndirectAddressBadFragment)) {
        print_defects(result);
    }
    CHECK(result.has(adfs::DefectCode::IndirectAddressBadFragment));
}

void test_directory_checksum_tamper_detected() {
    Fixture fixture = make_valid_fixture();
    fixture.image[kRootDirectoryOffset + adfs::kDirectorySize - 1] ^= 0xFF;

    adfs::AuditResult result = fixture.audit();
    CHECK(result.has(adfs::DefectCode::DirectoryChecksumMismatch));
}

void test_checksum_helpers_have_stable_vectors() {
    const std::uint8_t zero_boot[adfs::kBootBlockSize] = {};
    CHECK_EQ(adfs::boot_checksum(zero_boot), static_cast<std::uint8_t>(0));

    std::vector<std::uint8_t> directory(adfs::kDirectorySize, 0);
    directory[0] = 1;
    std::copy_n("Hugo", 4, directory.begin() + 1);
    directory[5] = 'A';
    const auto checksum = adfs::directory_checksum(directory.data(), directory.size());
    CHECK(checksum.has_value());
    CHECK_EQ(adfs::directory_checksum(directory.data(), directory.size()).value(),
             checksum.value());
}

} // namespace

int main() {
    std::cout << "Running ADFS FileCore audit unit tests\n";

    test_valid_fixture_is_clean();
    test_boot_checksum_tamper_detected();
    test_zone_checksum_tamper_detected();
    test_cross_check_mismatch_detected();
    test_bit_level_free_link_cycle_detected();
    test_free_link_out_of_zone_boundary_detected();
    test_missing_terminator_detected();
    test_fragment_alias_detected();
    test_overlapping_fragment_intervals_are_aliases();
    test_double_magic_mismatch_detected();
    test_directory_cycle_detected();
    test_filename_slash_separator_detected();
    test_filename_backslash_separator_detected();
    test_unallocated_indirect_address_detected();
    test_bad_block_indirect_address_detected();
    test_directory_checksum_tamper_detected();
    test_checksum_helpers_have_stable_vectors();

    if (g_check_failures != 0) {
        std::cerr << g_check_failures << " assertion check(s) failed\n";
        return 1;
    }
    std::cout << "All ADFS audit tests passed\n";
    return 0;
}
