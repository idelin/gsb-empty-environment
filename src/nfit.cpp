#include "nfit_security/nfit.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <iomanip>
#include <limits>
#include <sstream>
#include <unordered_map>

namespace nfit_security {

namespace {

std::uint16_t read_le16(const std::uint8_t* pointer) {
    return static_cast<std::uint16_t>(pointer[0]) |
           static_cast<std::uint16_t>(static_cast<std::uint16_t>(pointer[1]) << 8);
}

std::uint32_t read_le32(const std::uint8_t* pointer) {
    return static_cast<std::uint32_t>(pointer[0]) |
           (static_cast<std::uint32_t>(pointer[1]) << 8) |
           (static_cast<std::uint32_t>(pointer[2]) << 16) |
           (static_cast<std::uint32_t>(pointer[3]) << 24);
}

std::uint64_t read_le64(const std::uint8_t* pointer) {
    std::uint64_t value = 0;
    for (int index = 0; index < 8; ++index) {
        value |= static_cast<std::uint64_t>(pointer[index]) << (8 * index);
    }
    return value;
}

bool bytes_all_zero(const std::uint8_t* pointer, std::size_t count) {
    for (std::size_t index = 0; index < count; ++index) {
        if (pointer[index] != 0) {
            return false;
        }
    }
    return true;
}

std::string fixed_text(const char* pointer, std::size_t count) {
    std::string text(pointer, count);
    while (!text.empty() && (text.back() == '\0' || text.back() == ' ')) {
        text.pop_back();
    }
    return text;
}

int hex_digit_value(char character) {
    if (character >= '0' && character <= '9') return character - '0';
    if (character >= 'a' && character <= 'f') return character - 'a' + 10;
    if (character >= 'A' && character <= 'F') return character - 'A' + 10;
    return -1;
}

std::optional<std::uint32_t> parse_hex_prefix(std::string_view text, std::size_t offset, std::size_t count) {
    if (offset + count > text.size()) return std::nullopt;
    std::uint32_t value = 0;
    for (std::size_t index = 0; index < count; ++index) {
        const int digit = hex_digit_value(text[offset + index]);
        if (digit < 0) return std::nullopt;
        value = (value << 4) | static_cast<std::uint32_t>(digit);
    }
    return value;
}

void append_hex_byte(std::ostringstream& stream, std::uint8_t value) {
    stream << std::hex << std::uppercase << std::setw(2) << std::setfill('0')
           << static_cast<unsigned int>(value);
}

Guid make_guid(std::string_view text) {
    return *Guid::parse_canonical(text);
}

bool is_virtual_category(GuidCategory category) {
    return category == GuidCategory::VolatileVirtualDisk ||
           category == GuidCategory::VolatileVirtualCd ||
           category == GuidCategory::PersistentVirtualDisk ||
           category == GuidCategory::PersistentVirtualCd;
}

void parse_spa_range(NfitTable& table, const std::uint8_t* data, std::uint16_t length,
                    std::size_t offset, ValidationReport& report) {
    SpaRange range;
    range.structure_length = length;
    range.offset = offset;

    constexpr std::uint16_t kMinimumSize = 56;
    if (length < kMinimumSize) {
        report.add_error(IssueCode::StructureMinimumLength,
                         "SPA Range Structure requires at least 56 bytes", offset, 0, 0);
        return;
    }

    range.index = read_le16(data + 4);
    range.flags = read_le16(data + 6);
    range.reserved = read_le32(data + 8);
    range.proximity_domain = read_le32(data + 12);
    std::memcpy(range.address_guid.bytes.data(), data + 16, 16);
    range.base = read_le64(data + 32);
    range.length = read_le64(data + 40);
    range.memory_mapping_attribute = read_le64(data + 48);

    if (range.reserved != 0) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "SPA Range reserved DWORD is non-zero", offset + 8, 0, range.index);
    }
    if ((range.flags & ~static_cast<std::uint16_t>(0x0007)) != 0) {
        report.add_error(IssueCode::UndefinedFlags,
                         "SPA Range flags contain undefined bits", offset + 6, 0, range.index);
    }
    if ((range.flags & 0x0004) != 0 && length < 64) {
        report.add_error(IssueCode::StructureLengthMismatch,
                         "Location Cookie Valid flag requires a 64-byte SPA Range",
                         offset + 6, 0, range.index);
    }
    if (length >= 64) {
        range.has_location_cookie = true;
        range.location_cookie = read_le64(data + 56);
    }
    if (length > 64 && !bytes_all_zero(data + 64, length - 64)) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "SPA Range trailing reserved bytes are non-zero",
                         offset + 64, 0, range.index);
    }

    table.spa_ranges.push_back(std::move(range));
}

void parse_region_mapping(NfitTable& table, const std::uint8_t* data, std::uint16_t length,
                         std::size_t offset, ValidationReport& report) {
    RegionMapping mapping;
    mapping.structure_length = length;
    mapping.offset = offset;

    constexpr std::uint16_t kMinimumSize = 48;
    if (length < kMinimumSize) {
        report.add_error(IssueCode::StructureMinimumLength,
                         "Region Mapping Structure requires at least 48 bytes", offset, 1, 0);
        return;
    }

    mapping.device_handle = read_le32(data + 4);
    mapping.memory_device_physical_id = read_le16(data + 8);
    mapping.memory_device_region_id = read_le16(data + 10);
    mapping.spa_index = read_le16(data + 12);
    mapping.control_region_index = read_le16(data + 14);
    mapping.region_size = read_le64(data + 16);
    mapping.region_offset = read_le64(data + 24);
    mapping.physical_address_region_base = read_le64(data + 32);
    mapping.interleave_index = read_le16(data + 40);
    mapping.interleave_ways = read_le16(data + 42);
    mapping.state_flags = read_le16(data + 44);
    mapping.reserved = read_le16(data + 46);

    if (mapping.reserved != 0) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Region Mapping reserved WORD is non-zero", offset + 46, 1,
                         mapping.spa_index);
    }
    if ((mapping.state_flags & ~static_cast<std::uint16_t>(0x007F)) != 0) {
        report.add_error(IssueCode::UndefinedFlags,
                         "NVDIMM State Flags contain reserved bits", offset + 44, 1,
                         mapping.spa_index);
    }
    if (length > 48 && !bytes_all_zero(data + 48, length - 48)) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Region Mapping trailing reserved bytes are non-zero",
                         offset + 48, 1, mapping.spa_index);
    }

    table.region_mappings.push_back(std::move(mapping));
}

void parse_interleave(NfitTable& table, const std::uint8_t* data, std::uint16_t length,
                     std::size_t offset, ValidationReport& report) {
    Interleave interleave;
    interleave.structure_length = length;
    interleave.offset = offset;

    constexpr std::uint16_t kFixedSize = 12;
    if (length < kFixedSize) {
        report.add_error(IssueCode::StructureMinimumLength,
                         "Interleave Structure requires at least 12 bytes", offset, 2, 0);
        return;
    }

    interleave.index = read_le16(data + 4);
    interleave.line_count = read_le16(data + 6);
    interleave.line_size = read_le32(data + 8);

    std::uint64_t array_bytes = 0;
    const bool array_mul_ok = checked_mul_u64(interleave.line_count, 4, array_bytes);
    std::uint64_t required_size = kFixedSize;
    if (array_mul_ok) {
        required_size += array_bytes;
    } else {
        required_size = std::numeric_limits<std::uint64_t>::max();
    }

    if (!checked_mul_u64(interleave.line_count, interleave.line_size, interleave.line_span)) {
        interleave.line_span_overflow = true;
        report.add_error(IssueCode::InterleaveProductOverflow,
                         "Number of lines times line size overflows uint64_t",
                         offset + 6, 2, interleave.index);
    }
    if (interleave.line_count == 0) {
        report.add_error(IssueCode::InterleaveInvalidLineSize,
                         "Interleave line count must be non-zero", offset + 6, 2,
                         interleave.index);
    }
    if (interleave.line_size == 0) {
        report.add_error(IssueCode::InterleaveInvalidLineSize,
                         "Interleave line size must be non-zero", offset + 8, 2,
                         interleave.index);
    }
    if (required_size > length) {
        report.add_error(IssueCode::InterleaveArrayOutOfBounds,
                         "Interleave offset array extends beyond Structure Length",
                         offset + 12, 2, interleave.index);
    }

    const std::size_t available_entries = (length - kFixedSize) / sizeof(std::uint32_t);
    const std::size_t entries_to_read =
        std::min<std::size_t>(interleave.line_count, available_entries);
    interleave.offsets.reserve(entries_to_read);
    for (std::size_t index = 0; index < entries_to_read; ++index) {
        interleave.offsets.push_back(read_le32(data + kFixedSize + index * 4));
    }

    table.interleaves.push_back(std::move(interleave));
}

void parse_control_region(NfitTable& table, const std::uint8_t* data, std::uint16_t length,
                          std::size_t offset, ValidationReport& report) {
    ControlRegion control;
    control.structure_length = length;
    control.offset = offset;

    constexpr std::uint16_t kMinimumSize = 80;
    if (length < kMinimumSize) {
        report.add_error(IssueCode::StructureMinimumLength,
                         "Control Region Structure requires at least 80 bytes", offset, 4, 0);
        return;
    }

    control.index = read_le16(data + 4);
    control.vendor_id = read_le16(data + 6);
    control.device_id = read_le16(data + 8);
    control.revision_id = read_le16(data + 10);
    control.subsystem_vendor_id = read_le16(data + 12);
    control.subsystem_device_id = read_le16(data + 14);
    control.subsystem_revision_id = read_le16(data + 16);
    control.valid_fields = data[18];
    control.manufacturing_location = data[19];
    control.manufacturing_date = read_le16(data + 20);
    control.manufacturing_reserved = read_le16(data + 22);
    control.serial_number = read_le32(data + 24);
    control.region_format_code = read_le16(data + 28);
    control.block_control_windows = read_le16(data + 30);
    control.block_control_window_size = read_le64(data + 32);
    control.command_register_offset = read_le64(data + 40);
    control.command_register_size = read_le64(data + 48);
    control.status_register_offset = read_le64(data + 56);
    control.status_register_size = read_le64(data + 64);
    control.flags = read_le16(data + 72);
    std::memcpy(control.tail_reserved.data(), data + 74, control.tail_reserved.size());

    if (control.manufacturing_reserved != 0) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Control Region manufacturing reserved WORD is non-zero",
                         offset + 22, 4, control.index);
    }
    if ((control.valid_fields & ~static_cast<std::uint8_t>(0x01)) != 0) {
        report.add_error(IssueCode::UndefinedFlags,
                         "Control Region Valid Fields contain reserved bits",
                         offset + 18, 4, control.index);
    }
    if ((control.flags & ~static_cast<std::uint16_t>(0x0001)) != 0) {
        report.add_error(IssueCode::UndefinedFlags,
                         "Control Region flags contain reserved bits",
                         offset + 72, 4, control.index);
    }
    if (!bytes_all_zero(data + 74, 6)) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Control Region tail reserved bytes are non-zero",
                         offset + 74, 4, control.index);
    }
    if (length > 80 && !bytes_all_zero(data + 80, length - 80)) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Control Region trailing reserved bytes are non-zero",
                         offset + 80, 4, control.index);
    }

    table.control_regions.push_back(std::move(control));
}

void parse_flush_hint(NfitTable& table, const std::uint8_t* data, std::uint16_t length,
                      std::size_t offset, ValidationReport& report) {
    FlushHint flush;
    flush.structure_length = length;
    flush.offset = offset;

    constexpr std::uint16_t kFixedSize = 16;
    if (length < kFixedSize) {
        report.add_error(IssueCode::StructureMinimumLength,
                         "Flush Hint Address Structure requires at least 16 bytes",
                         offset, 6, 0);
        return;
    }

    flush.device_handle = read_le32(data + 4);
    flush.hint_count = read_le16(data + 8);
    std::memcpy(flush.reserved.data(), data + 10, flush.reserved.size());

    std::uint64_t address_bytes = 0;
    const bool multiply_ok = checked_mul_u64(flush.hint_count, 8, address_bytes);
    const std::uint64_t required_size = multiply_ok ? kFixedSize + address_bytes
                                                    : std::numeric_limits<std::uint64_t>::max();
    if (required_size > length) {
        report.add_error(IssueCode::StructureLengthOutOfBounds,
                         "Flush Hint address array extends beyond Structure Length",
                         offset + 16, 6, flush.device_handle);
    }
    if (!bytes_all_zero(data + 10, 6)) {
        report.add_error(IssueCode::ReservedFieldNonZero,
                         "Flush Hint reserved bytes are non-zero", offset + 10, 6,
                         flush.device_handle);
    }

    const std::size_t available_entries = (length - kFixedSize) / sizeof(std::uint64_t);
    const std::size_t entries_to_read =
        std::min<std::size_t>(flush.hint_count, available_entries);
    flush.addresses.reserve(entries_to_read);
    for (std::size_t index = 0; index < entries_to_read; ++index) {
        flush.addresses.push_back(read_le64(data + kFixedSize + index * 8));
    }

    table.flush_hints.push_back(std::move(flush));
}

} // namespace

bool checked_add_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (right > std::numeric_limits<std::uint64_t>::max() - left) {
        return false;
    }
    result = left + right;
    return true;
}

bool checked_mul_u64(std::uint64_t left, std::uint64_t right, std::uint64_t& result) {
    if (left != 0 && right > std::numeric_limits<std::uint64_t>::max() / left) {
        return false;
    }
    result = left * right;
    return true;
}

std::optional<Guid> Guid::parse_canonical(std::string_view text) {
    if (text.size() != 36 || text[8] != '-' || text[13] != '-' || text[18] != '-' ||
        text[23] != '-') {
        return std::nullopt;
    }

    const auto data1 = parse_hex_prefix(text, 0, 8);
    const auto data2 = parse_hex_prefix(text, 9, 4);
    const auto data3 = parse_hex_prefix(text, 14, 4);
    if (!data1 || !data2 || !data3) return std::nullopt;

    Guid guid;
    guid.bytes[0] = static_cast<std::uint8_t>(*data1 & 0xFF);
    guid.bytes[1] = static_cast<std::uint8_t>((*data1 >> 8) & 0xFF);
    guid.bytes[2] = static_cast<std::uint8_t>((*data1 >> 16) & 0xFF);
    guid.bytes[3] = static_cast<std::uint8_t>((*data1 >> 24) & 0xFF);
    guid.bytes[4] = static_cast<std::uint8_t>(*data2 & 0xFF);
    guid.bytes[5] = static_cast<std::uint8_t>((*data2 >> 8) & 0xFF);
    guid.bytes[6] = static_cast<std::uint8_t>(*data3 & 0xFF);
    guid.bytes[7] = static_cast<std::uint8_t>((*data3 >> 8) & 0xFF);

    for (std::size_t byte_index = 0; byte_index < 8; ++byte_index) {
        const std::size_t first_position = byte_index < 2 ? 19 + byte_index * 2
                                                          : 24 + (byte_index - 2) * 2;
        const int high = hex_digit_value(text[first_position]);
        const int low = hex_digit_value(text[first_position + 1]);
        if (high < 0 || low < 0) return std::nullopt;
        guid.bytes[8 + byte_index] = static_cast<std::uint8_t>((high << 4) | low);
    }
    return guid;
}

std::string Guid::canonical_string() const {
    std::ostringstream stream;
    const std::uint32_t data1 = read_le32(bytes.data());
    const std::uint16_t data2 = read_le16(bytes.data() + 4);
    const std::uint16_t data3 = read_le16(bytes.data() + 6);
    stream << std::hex << std::uppercase << std::setfill('0')
           << std::setw(8) << data1 << '-'
           << std::setw(4) << data2 << '-'
           << std::setw(4) << data3 << '-';
    for (std::size_t index = 8; index < 16; ++index) {
        if (index == 10) stream << '-';
        append_hex_byte(stream, bytes[index]);
    }
    return stream.str();
}

bool Guid::is_zero() const {
    return bytes_all_zero(bytes.data(), bytes.size());
}

GuidCategory classify_guid(const Guid& guid) {
    static const Guid persistent = make_guid("66f0d379-b4f3-4074-ac43-0d3318b78cdb");
    static const Guid control = make_guid("92f701f6-13b4-405d-910b-299367e8234c");
    static const Guid data_region = make_guid("91af0530-5d86-470e-a6b0-0a2db9408249");
    static const Guid volatile_memory = make_guid("7305944f-fdda-44e3-b16c-3f22d252e5d0");
    static const Guid volatile_vdisk = make_guid("77ab535a-45fc-624b-5560-f7b281d1f96e");
    static const Guid volatile_vcd = make_guid("3d5abd30-4175-87ce-6d64-d2ade523c4bb");
    static const Guid persistent_vdisk = make_guid("5cea02c9-4d07-69d3-269f-4496fbe096f9");
    static const Guid persistent_vcd = make_guid("08018188-42cd-bb48-100f-5387d53ded3d");

    if (guid == persistent) return GuidCategory::ByteAddressablePersistentMemory;
    if (guid == control) return GuidCategory::ControlRegion;
    if (guid == data_region) return GuidCategory::BlockDataWindow;
    if (guid == volatile_memory) return GuidCategory::VolatileMemory;
    if (guid == volatile_vdisk) return GuidCategory::VolatileVirtualDisk;
    if (guid == volatile_vcd) return GuidCategory::VolatileVirtualCd;
    if (guid == persistent_vdisk) return GuidCategory::PersistentVirtualDisk;
    if (guid == persistent_vcd) return GuidCategory::PersistentVirtualCd;
    return GuidCategory::Unknown;
}

const std::vector<Guid>& known_nfit_guids() {
    static const std::vector<Guid> guids = {
        make_guid("66f0d379-b4f3-4074-ac43-0d3318b78cdb"),
        make_guid("92f701f6-13b4-405d-910b-299367e8234c"),
        make_guid("91af0530-5d86-470e-a6b0-0a2db9408249"),
        make_guid("7305944f-fdda-44e3-b16c-3f22d252e5d0"),
        make_guid("77ab535a-45fc-624b-5560-f7b281d1f96e"),
        make_guid("3d5abd30-4175-87ce-6d64-d2ade523c4bb"),
        make_guid("5cea02c9-4d07-69d3-269f-4496fbe096f9"),
        make_guid("08018188-42cd-bb48-100f-5387d53ded3d"),
    };
    return guids;
}

bool PhysicalRange::end_checked(std::uint64_t& end) const {
    return checked_add_u64(base, length, end);
}

bool PhysicalRange::contains(std::uint64_t address) const {
    std::uint64_t end = 0;
    return end_checked(end) && address >= base && address < end;
}

bool ranges_overlap(const PhysicalRange& left, const PhysicalRange& right) {
    std::uint64_t left_end = 0;
    std::uint64_t right_end = 0;
    if (!left.end_checked(left_end)) left_end = std::numeric_limits<std::uint64_t>::max();
    if (!right.end_checked(right_end)) right_end = std::numeric_limits<std::uint64_t>::max();
    return left.base < right_end && right.base < left_end;
}

std::string AcpiHeader::signature_text() const { return fixed_text(signature.data(), signature.size()); }
std::string AcpiHeader::oem_id_text() const { return fixed_text(oem_id.data(), oem_id.size()); }
std::string AcpiHeader::oem_table_id_text() const {
    return fixed_text(oem_table_id.data(), oem_table_id.size());
}
std::string AcpiHeader::creator_id_text() const {
    return fixed_text(creator_id.data(), creator_id.size());
}

bool ValidationReport::ok() const {
    return std::none_of(issues.begin(), issues.end(),
                        [](const Issue& issue) { return issue.severity == Severity::Error; });
}

bool ValidationReport::has_code(IssueCode code) const {
    return std::any_of(issues.begin(), issues.end(),
                       [code](const Issue& issue) { return issue.code == code; });
}

std::vector<const Issue*> ValidationReport::errors() const {
    std::vector<const Issue*> result;
    for (const Issue& issue : issues) {
        if (issue.severity == Severity::Error) result.push_back(&issue);
    }
    return result;
}

void ValidationReport::add_error(IssueCode code, std::string message, std::size_t offset,
                                 std::uint16_t structure_type, std::uint32_t structure_index) {
    issues.push_back({Severity::Error, code, std::move(message), offset, structure_type,
                      structure_index});
}

void ValidationReport::add_warning(IssueCode code, std::string message, std::size_t offset,
                                   std::uint16_t structure_type, std::uint32_t structure_index) {
    issues.push_back({Severity::Warning, code, std::move(message), offset, structure_type,
                      structure_index});
}

std::string ValidationReport::to_string() const {
    std::ostringstream stream;
    for (const Issue& issue : issues) {
        stream << (issue.severity == Severity::Error ? "ERROR" : "WARN") << ' '
               << issue_code_name(issue.code) << ": " << issue.message;
        if (issue.offset != 0) stream << " at byte offset " << issue.offset;
        stream << '\n';
    }
    return stream.str();
}

bool GuidAllowlist::contains(const Guid& guid) const {
    if (include_known_nfit_guids && classify_guid(guid) != GuidCategory::Unknown) return true;
    return std::any_of(guids.begin(), guids.end(),
                       [&](const Guid& candidate) { return candidate == guid; });
}

GuidAllowlist GuidAllowlist::default_allowlist() {
    GuidAllowlist result;
    result.guids = known_nfit_guids();
    result.include_known_nfit_guids = true;
    return result;
}

NfitTable decode_nfit(const std::uint8_t* data, std::size_t size, ValidationReport& report) {
    NfitTable table;
    if (data == nullptr || size < kNfitHeaderSize) {
        report.add_error(IssueCode::BufferTooSmall,
                         "NFIT buffer must contain the 40-byte NFIT header");
        return table;
    }

    std::memcpy(table.header.signature.data(), data, 4);
    table.header.length = read_le32(data + 4);
    table.header.revision = data[8];
    table.header.checksum = data[9];
    std::memcpy(table.header.oem_id.data(), data + 10, table.header.oem_id.size());
    std::memcpy(table.header.oem_table_id.data(), data + 16,
                table.header.oem_table_id.size());
    table.header.oem_revision = read_le32(data + 24);
    std::memcpy(table.header.creator_id.data(), data + 28, table.header.creator_id.size());
    table.header.creator_revision = read_le32(data + 32);
    table.header.nfit_reserved = read_le32(data + 36);

    if (table.header.signature_text() != "NFIT") {
        report.add_error(IssueCode::BadSignature, "ACPI table signature is not NFIT", 0);
    }
    if (table.header.length < kNfitHeaderSize) {
        report.add_error(IssueCode::TableLengthTooSmall,
                         "NFIT Length is smaller than the 40-byte header", 4);
        return table;
    }
    if (table.header.length > size) {
        report.add_error(IssueCode::TableLengthExceedsBuffer,
                         "NFIT Length extends beyond the supplied byte buffer", 4);
        return table;
    }

    std::uint8_t checksum = 0;
    for (std::uint32_t index = 0; index < table.header.length; ++index) {
        checksum = static_cast<std::uint8_t>(checksum + data[index]);
    }
    if (checksum != 0) {
        report.add_error(IssueCode::BadChecksum, "NFIT table checksum does not sum to zero", 9);
    }
    if (table.header.nfit_reserved != 0) {
        report.add_error(IssueCode::NfitReservedNonZero,
                         "NFIT 4-byte reserved header field is non-zero", 36);
    }

    std::size_t cursor = kNfitHeaderSize;
    while (cursor < table.header.length) {
        if (table.header.length - cursor < 4) {
            report.add_error(IssueCode::StructureHeaderTruncated,
                             "NFIT substructure common header is truncated", cursor);
            break;
        }

        const std::uint16_t type = read_le16(data + cursor);
        const std::uint16_t length = read_le16(data + cursor + 2);
        const std::uint64_t structure_end = static_cast<std::uint64_t>(cursor) + length;
        if (length < 4 || structure_end > table.header.length) {
            report.add_error(IssueCode::StructureLengthOutOfBounds,
                             "NFIT substructure Length is outside the table", cursor, type);
            break;
        }

        const std::uint8_t* structure_data = data + cursor;
        switch (static_cast<StructureType>(type)) {
            case StructureType::SpaRange:
                parse_spa_range(table, structure_data, length, cursor, report);
                break;
            case StructureType::RegionMapping:
                parse_region_mapping(table, structure_data, length, cursor, report);
                break;
            case StructureType::Interleave:
                parse_interleave(table, structure_data, length, cursor, report);
                break;
            case StructureType::ControlRegion:
                parse_control_region(table, structure_data, length, cursor, report);
                break;
            case StructureType::FlushHint:
                parse_flush_hint(table, structure_data, length, cursor, report);
                break;
            case StructureType::SmbiosManagement:
            case StructureType::BlockDataWindow:
            case StructureType::PlatformCapabilities:
            default:
                table.other_structures.push_back(
                    OtherStructure{type, length, cursor,
                                   std::vector<std::uint8_t>(structure_data,
                                                             structure_data + length)});
                break;
        }

        cursor += length;
    }

    if (table.spa_ranges.empty() && table.region_mappings.empty() &&
        table.interleaves.empty() && table.control_regions.empty() &&
        table.flush_hints.empty() && table.other_structures.empty()) {
        report.add_warning(IssueCode::EmptyNfit, "NFIT contains no substructures",
                           kNfitHeaderSize);
    }
    return table;
}

NfitTable decode_nfit(const std::vector<std::uint8_t>& buffer, ValidationReport& report) {
    return decode_nfit(buffer.data(), buffer.size(), report);
}

void validate_nfit(const NfitTable& table, const ValidationOptions& options,
                   ValidationReport& report) {
    std::unordered_map<std::uint16_t, const SpaRange*> spa_by_index;
    spa_by_index.reserve(table.spa_ranges.size() * 2 + 1);
    for (const SpaRange& spa : table.spa_ranges) {
        const GuidCategory category = classify_guid(spa.address_guid);
        if (spa.index == 0 && !is_virtual_category(category)) {
            report.add_error(IssueCode::ZeroSpaIndex,
                             "Non-virtual SPA Range Structure Index must be non-zero",
                             spa.offset + 4, 0, spa.index);
        }
        if (!spa_by_index.emplace(spa.index, &spa).second) {
            report.add_error(IssueCode::DuplicateSpaIndex,
                             "SPA Range Structure Index is duplicated", spa.offset + 4, 0,
                             spa.index);
        }
        if (!options.guid_allowlist.contains(spa.address_guid)) {
            report.add_error(IssueCode::UnknownAddressGuid,
                             "SPA Address Range Type GUID is not in the trusted allowlist",
                             spa.offset + 16, 0, spa.index);
        }
        if (spa.length == 0) {
            report.add_error(IssueCode::InvalidSpaLength, "SPA Range length is zero",
                             spa.offset + 40, 0, spa.index);
        }
        if (options.enforce_page_alignment && options.page_size != 0) {
            if (spa.base % options.page_size != 0 || spa.length % options.page_size != 0) {
                report.add_error(IssueCode::RangeNotPageAligned,
                                 "SPA base and length must be page aligned", spa.offset + 32,
                                 0, spa.index);
            }
        }

        std::uint64_t end = 0;
        if (!checked_add_u64(spa.base, spa.length, end)) {
            report.add_error(IssueCode::AddressWrap,
                             "SPA base plus length wraps uint64_t address space",
                             spa.offset + 32, 0, spa.index);
        }
    }

    std::unordered_map<std::uint16_t, const Interleave*> interleave_by_index;
    interleave_by_index.reserve(table.interleaves.size() * 2 + 1);
    for (const Interleave& interleave : table.interleaves) {
        if (!interleave_by_index.emplace(interleave.index, &interleave).second) {
            report.add_error(IssueCode::DuplicateStructureIndex,
                             "Interleave Structure Index is duplicated",
                             interleave.offset + 4, 2, interleave.index);
        }
    }

    std::unordered_map<std::uint16_t, const ControlRegion*> control_by_index;
    control_by_index.reserve(table.control_regions.size() * 2 + 1);
    for (const ControlRegion& control : table.control_regions) {
        if (!control_by_index.emplace(control.index, &control).second) {
            report.add_error(IssueCode::DuplicateStructureIndex,
                             "Control Region Structure Index is duplicated",
                             control.offset + 4, 4, control.index);
        }
    }

    for (std::size_t left_index = 0; left_index < table.spa_ranges.size(); ++left_index) {
        const SpaRange& left = table.spa_ranges[left_index];
        std::uint64_t left_end = 0;
        if (!checked_add_u64(left.base, left.length, left_end)) continue;
        for (std::size_t right_index = left_index + 1;
             right_index < table.spa_ranges.size(); ++right_index) {
            const SpaRange& right = table.spa_ranges[right_index];
            std::uint64_t right_end = 0;
            if (!checked_add_u64(right.base, right.length, right_end)) continue;
            if (left.base < right_end && right.base < left_end) {
                report.add_error(IssueCode::SpaRangesOverlap,
                                 "SPA ranges overlap", right.offset, 0, right.index);
            }
        }
    }

    for (const PhysicalRange& host_range : options.host_reserved_ranges) {
        std::uint64_t host_end = 0;
        if (!host_range.end_checked(host_end)) {
            report.add_error(IssueCode::HostRangeInvalid,
                             "Caller-provided host reserved range wraps uint64_t");
            continue;
        }
        for (const SpaRange& spa : table.spa_ranges) {
            std::uint64_t spa_end = 0;
            if (!checked_add_u64(spa.base, spa.length, spa_end)) continue;
            if (spa.base < host_end && host_range.base < spa_end) {
                report.add_error(IssueCode::HostReservedConflict,
                                 "SPA range intersects caller-provided E820/MMIO forbidden range: " +
                                     host_range.label,
                                 spa.offset + 32, 0, spa.index);
            }
        }
    }

    for (const RegionMapping& mapping : table.region_mappings) {
        const auto spa_it = spa_by_index.find(mapping.spa_index);
        if (spa_it == spa_by_index.end()) {
            report.add_error(IssueCode::DanglingSpaReference,
                             "Region Mapping references missing SPA Range Structure Index",
                             mapping.offset + 12, 1, mapping.spa_index);
        } else if (mapping.region_size > spa_it->second->length) {
            report.add_error(IssueCode::MappingExceedsSpa,
                             "Region Mapping size exceeds referenced SPA range length",
                             mapping.offset + 16, 1, mapping.spa_index);
        }

        std::uint64_t mapping_end = 0;
        if (!checked_add_u64(mapping.region_offset, mapping.region_size, mapping_end)) {
            report.add_error(IssueCode::MappingOffsetOverflow,
                             "Region Mapping offset plus size overflows uint64_t",
                             mapping.offset + 24, 1, mapping.spa_index);
        }

        const auto interleave_it = interleave_by_index.find(mapping.interleave_index);
        if (interleave_it == interleave_by_index.end()) {
            report.add_error(IssueCode::DanglingInterleaveReference,
                             "Region Mapping references missing Interleave Structure Index",
                             mapping.offset + 40, 1, mapping.interleave_index);
        } else if (options.enforce_mapping_interleave_ways &&
                   mapping.interleave_ways != interleave_it->second->line_count) {
            report.add_error(IssueCode::InterleaveWaysMismatch,
                             "Region Mapping Interleave Ways differs from Interleave line count",
                             mapping.offset + 42, 1, mapping.interleave_index);
        }

        if (control_by_index.find(mapping.control_region_index) == control_by_index.end()) {
            report.add_error(IssueCode::DanglingControlReference,
                             "Region Mapping references missing Control Region Structure Index",
                             mapping.offset + 14, 1, mapping.control_region_index);
        }
    }

    if (options.reject_unknown_structures) {
        for (const OtherStructure& other : table.other_structures) {
            if (other.type > static_cast<std::uint16_t>(StructureType::PlatformCapabilities)) {
                report.add_error(IssueCode::UnknownStructureRejected,
                                 "Unknown NFIT substructure type is not allowed", other.offset,
                                 other.type);
            }
        }
    }
}

NfitParseResult parse_nfit(const std::uint8_t* data, std::size_t size,
                           const ValidationOptions& options) {
    NfitParseResult result;
    result.table = decode_nfit(data, size, result.report);
    validate_nfit(result.table, options, result.report);
    result.ok = result.report.ok();
    return result;
}

NfitParseResult parse_nfit(const std::vector<std::uint8_t>& buffer,
                           const ValidationOptions& options) {
    return parse_nfit(buffer.data(), buffer.size(), options);
}

const SpaRange* NfitTable::find_spa(std::uint16_t index) const {
    for (const SpaRange& range : spa_ranges) {
        if (range.index == index) return &range;
    }
    return nullptr;
}

const Interleave* NfitTable::find_interleave(std::uint16_t index) const {
    for (const Interleave& structure : interleaves) {
        if (structure.index == index) return &structure;
    }
    return nullptr;
}

const ControlRegion* NfitTable::find_control_region(std::uint16_t index) const {
    for (const ControlRegion& structure : control_regions) {
        if (structure.index == index) return &structure;
    }
    return nullptr;
}

std::vector<const SpaRange*> NfitTable::ranges_containing(std::uint64_t address) const {
    std::vector<const SpaRange*> result;
    for (const SpaRange& range : spa_ranges) {
        if (range.physical_range().contains(address)) result.push_back(&range);
    }
    return result;
}

std::vector<const RegionMapping*> NfitTable::mappings_for_spa(std::uint16_t spa_index) const {
    std::vector<const RegionMapping*> result;
    for (const RegionMapping& mapping : region_mappings) {
        if (mapping.spa_index == spa_index) result.push_back(&mapping);
    }
    return result;
}

std::vector<const FlushHint*> NfitTable::flush_hints_for_device(
    std::uint32_t device_handle) const {
    std::vector<const FlushHint*> result;
    for (const FlushHint& flush : flush_hints) {
        if (flush.device_handle == device_handle) result.push_back(&flush);
    }
    return result;
}

std::string issue_code_name(IssueCode code) {
    switch (code) {
        case IssueCode::None: return "None";
        case IssueCode::BufferTooSmall: return "BufferTooSmall";
        case IssueCode::BadSignature: return "BadSignature";
        case IssueCode::TableLengthTooSmall: return "TableLengthTooSmall";
        case IssueCode::TableLengthExceedsBuffer: return "TableLengthExceedsBuffer";
        case IssueCode::BadChecksum: return "BadChecksum";
        case IssueCode::NfitReservedNonZero: return "NfitReservedNonZero";
        case IssueCode::StructureHeaderTruncated: return "StructureHeaderTruncated";
        case IssueCode::StructureLengthOutOfBounds: return "StructureLengthOutOfBounds";
        case IssueCode::StructureMinimumLength: return "StructureMinimumLength";
        case IssueCode::StructureLengthMismatch: return "StructureLengthMismatch";
        case IssueCode::ReservedFieldNonZero: return "ReservedFieldNonZero";
        case IssueCode::UndefinedFlags: return "UndefinedFlags";
        case IssueCode::UnknownAddressGuid: return "UnknownAddressGuid";
        case IssueCode::DuplicateSpaIndex: return "DuplicateSpaIndex";
        case IssueCode::ZeroSpaIndex: return "ZeroSpaIndex";
        case IssueCode::InvalidSpaLength: return "InvalidSpaLength";
        case IssueCode::RangeNotPageAligned: return "RangeNotPageAligned";
        case IssueCode::AddressWrap: return "AddressWrap";
        case IssueCode::SpaRangesOverlap: return "SpaRangesOverlap";
        case IssueCode::HostRangeInvalid: return "HostRangeInvalid";
        case IssueCode::HostReservedConflict: return "HostReservedConflict";
        case IssueCode::DuplicateStructureIndex: return "DuplicateStructureIndex";
        case IssueCode::DanglingSpaReference: return "DanglingSpaReference";
        case IssueCode::DanglingInterleaveReference: return "DanglingInterleaveReference";
        case IssueCode::DanglingControlReference: return "DanglingControlReference";
        case IssueCode::MappingExceedsSpa: return "MappingExceedsSpa";
        case IssueCode::MappingOffsetOverflow: return "MappingOffsetOverflow";
        case IssueCode::InterleaveProductOverflow: return "InterleaveProductOverflow";
        case IssueCode::InterleaveArrayOutOfBounds: return "InterleaveArrayOutOfBounds";
        case IssueCode::InterleaveInvalidLineSize: return "InterleaveInvalidLineSize";
        case IssueCode::InterleaveWaysMismatch: return "InterleaveWaysMismatch";
        case IssueCode::UnknownStructureRejected: return "UnknownStructureRejected";
        case IssueCode::EmptyNfit: return "EmptyNfit";
    }
    return "UnknownIssue";
}

} // namespace nfit_security
