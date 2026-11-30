#include "acpi_dma.hpp"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

int failures = 0;

void check(bool condition, const std::string& message)
{
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        ++failures;
    }
}

template <typename T>
void check_ok(const acpi_dma::Result<T>& result, const std::string& message)
{
    check(result.has_value(), message + ": " + result.error().detail);
}

void write_u16(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint16_t value)
{
    bytes[offset] = static_cast<std::uint8_t>(value & 0x00FFU);
    bytes[offset + 1U] = static_cast<std::uint8_t>(value >> 8U);
}

void write_u32(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint32_t value)
{
    for (std::size_t index = 0U; index < 4U; ++index) {
        bytes[offset + index] =
            static_cast<std::uint8_t>((value >> static_cast<unsigned int>(index * 8U)) & 0xFFU);
    }
}

void write_u64(std::vector<std::uint8_t>& bytes, std::size_t offset, std::uint64_t value)
{
    for (std::size_t index = 0U; index < 8U; ++index) {
        bytes[offset + index] =
            static_cast<std::uint8_t>((value >> static_cast<unsigned int>(index * 8U)) & 0xFFU);
    }
}

void append(std::vector<std::uint8_t>& destination, const std::vector<std::uint8_t>& source)
{
    destination.insert(destination.end(), source.begin(), source.end());
}

std::vector<std::uint8_t> concatenate(
    std::initializer_list<std::vector<std::uint8_t>> parts)
{
    std::vector<std::uint8_t> result;
    for (const std::vector<std::uint8_t>& part : parts) {
        append(result, part);
    }
    return result;
}

std::vector<std::uint8_t> make_table(
    const std::array<char, 4>& signature,
    const std::vector<std::uint8_t>& body)
{
    std::vector<std::uint8_t> table(acpi_dma::kSdtHeaderSize + body.size(), 0U);
    for (std::size_t index = 0U; index < signature.size(); ++index) {
        table[index] = static_cast<std::uint8_t>(signature[index]);
    }
    write_u32(table, 4U, static_cast<std::uint32_t>(table.size()));
    table[8U] = 1U;
    table[9U] = 0U;
    std::copy(body.begin(), body.end(), table.begin() + 36);

    std::uint8_t sum = 0U;
    for (const std::uint8_t byte : table) {
        sum = static_cast<std::uint8_t>(sum + byte);
    }
    table[9U] = static_cast<std::uint8_t>(0U - sum);
    return table;
}

std::vector<std::uint8_t> make_scope(
    std::uint8_t type,
    std::uint8_t start_bus,
    const std::vector<std::uint8_t>& path)
{
    std::vector<std::uint8_t> scope(6U + path.size(), 0U);
    scope[0U] = type;
    scope[1U] = static_cast<std::uint8_t>(scope.size());
    scope[4U] = 0U;
    scope[5U] = start_bus;
    std::copy(path.begin(), path.end(), scope.begin() + 6);
    return scope;
}

std::vector<std::uint8_t> endpoint_scope(std::uint8_t bus, std::uint8_t device_function)
{
    return make_scope(
        acpi_dma::kDmarDeviceScopeEndpoint,
        bus,
        std::vector<std::uint8_t>{device_function, 0U});
}

std::vector<std::uint8_t> make_drhd(
    std::uint16_t segment,
    std::uint64_t base,
    bool include_all,
    const std::vector<std::vector<std::uint8_t>>& scopes)
{
    std::vector<std::uint8_t> drhd(16U, 0U);
    drhd[0U] = 0U;
    drhd[4U] = include_all ? 1U : 0U;
    write_u16(drhd, 6U, segment);
    write_u64(drhd, 8U, base);
    for (const std::vector<std::uint8_t>& scope : scopes) {
        append(drhd, scope);
    }
    write_u16(drhd, 2U, static_cast<std::uint16_t>(drhd.size()));
    return drhd;
}

std::vector<std::uint8_t> make_rmrr(
    std::uint16_t segment,
    std::uint64_t base,
    std::uint64_t limit,
    const std::vector<std::vector<std::uint8_t>>& scopes)
{
    std::vector<std::uint8_t> rmrr(24U, 0U);
    rmrr[0U] = 1U;
    write_u16(rmrr, 6U, segment);
    write_u64(rmrr, 8U, base);
    write_u64(rmrr, 16U, limit);
    for (const std::vector<std::uint8_t>& scope : scopes) {
        append(rmrr, scope);
    }
    write_u16(rmrr, 2U, static_cast<std::uint16_t>(rmrr.size()));
    return rmrr;
}

std::vector<std::uint8_t> make_atsr(
    std::uint16_t segment,
    bool all_ports,
    const std::vector<std::vector<std::uint8_t>>& scopes)
{
    std::vector<std::uint8_t> atsr(8U, 0U);
    atsr[0U] = 2U;
    atsr[4U] = all_ports ? 1U : 0U;
    write_u16(atsr, 6U, segment);
    for (const std::vector<std::uint8_t>& scope : scopes) {
        append(atsr, scope);
    }
    write_u16(atsr, 2U, static_cast<std::uint16_t>(atsr.size()));
    return atsr;
}

std::vector<std::uint8_t> make_dmar(
    std::uint8_t host_address_width,
    std::uint8_t flags,
    const std::vector<std::vector<std::uint8_t>>& subtables)
{
    std::vector<std::uint8_t> body(12U, 0U);
    body[0U] = host_address_width;
    body[1U] = flags;
    for (const std::vector<std::uint8_t>& subtable : subtables) {
        append(body, subtable);
    }
    return make_table(std::array<char, 4>{'D', 'M', 'A', 'R'}, body);
}

std::vector<std::uint8_t> make_ivhd(
    std::uint8_t type,
    std::uint16_t device_id,
    std::uint64_t base,
    std::uint16_t segment,
    const std::vector<std::uint8_t>& entries,
    std::uint64_t efr = 0U)
{
    const std::size_t header_size = type == 0x10U ? 24U : 40U;
    std::vector<std::uint8_t> ivhd(header_size, 0U);
    ivhd[0U] = type;
    write_u16(ivhd, 4U, device_id);
    write_u16(ivhd, 6U, 0x0040U);
    write_u64(ivhd, 8U, base);
    write_u16(ivhd, 16U, segment);
    if (type != 0x10U) {
        write_u64(ivhd, 24U, efr);
    }
    append(ivhd, entries);
    write_u16(ivhd, 2U, static_cast<std::uint16_t>(ivhd.size()));
    return ivhd;
}

std::vector<std::uint8_t> ivhd_select(std::uint16_t bdf)
{
    std::vector<std::uint8_t> entry(4U, 0U);
    entry[0U] = 2U;
    write_u16(entry, 1U, bdf);
    return entry;
}

std::vector<std::uint8_t> ivhd_range(std::uint16_t first, std::uint16_t last)
{
    std::vector<std::uint8_t> start(4U, 0U);
    std::vector<std::uint8_t> end(4U, 0U);
    start[0U] = 3U;
    write_u16(start, 1U, first);
    end[0U] = 4U;
    write_u16(end, 1U, last);
    return concatenate({start, end});
}

std::vector<std::uint8_t> ivhd_alias(std::uint16_t bdf, std::uint16_t alias)
{
    std::vector<std::uint8_t> entry(8U, 0U);
    entry[0U] = 66U;
    write_u16(entry, 1U, bdf);
    write_u16(entry, 5U, alias);
    return entry;
}

std::vector<std::uint8_t> ivhd_extended(std::uint16_t bdf, std::uint32_t data)
{
    std::vector<std::uint8_t> entry(8U, 0U);
    entry[0U] = 70U;
    write_u16(entry, 1U, bdf);
    write_u32(entry, 4U, data);
    return entry;
}

std::vector<std::uint8_t> make_ivmd(
    std::uint8_t type,
    std::uint16_t device_id,
    std::uint64_t base,
    std::uint64_t length)
{
    std::vector<std::uint8_t> ivmd(32U, 0U);
    ivmd[0U] = type;
    write_u16(ivmd, 2U, static_cast<std::uint16_t>(ivmd.size()));
    write_u16(ivmd, 4U, device_id);
    write_u16(ivmd, 6U, 0U);
    write_u64(ivmd, 16U, base);
    write_u64(ivmd, 24U, length);
    return ivmd;
}

std::vector<std::uint8_t> make_ivrs(
    std::uint32_t info,
    const std::vector<std::vector<std::uint8_t>>& subtables)
{
    std::vector<std::uint8_t> body(12U, 0U);
    write_u32(body, 0U, info);
    for (const std::vector<std::uint8_t>& subtable : subtables) {
        append(body, subtable);
    }
    return make_table(std::array<char, 4>{'I', 'V', 'R', 'S'}, body);
}

acpi_dma::MemoryMap safe_memory_map()
{
    return acpi_dma::MemoryMap{
        {0x00000000U, 0x00100000U, acpi_dma::MemoryType::ConventionalRam, "low RAM"},
        {0x00100000U, 0x00300000U, acpi_dma::MemoryType::KernelText, "kernel text"},
        {0x00300000U, 0x01000000U, acpi_dma::MemoryType::KernelData, "kernel data"},
        {0x01000000U, 0x10000000U, acpi_dma::MemoryType::ConventionalRam, "main RAM"},
        {0x10000000U, 0x10001000U, acpi_dma::MemoryType::AcpiReserved, "reserved scratch"},
        {0xF0000000U, 0x100000000ULL, acpi_dma::MemoryType::Mmio, "MMIO"}};
}

bool has_code(const acpi_dma::AuditReport& report, acpi_dma::AuditCode code)
{
    return std::any_of(
        report.findings.begin(),
        report.findings.end(),
        [code](const acpi_dma::AuditFinding& finding) { return finding.code == code; });
}

void test_valid_dmar()
{
    const std::uint16_t bdf = acpi_dma::make_bdf(2U, 3U, 0U);
    const std::uint8_t device_function = static_cast<std::uint8_t>((3U << 3U) | 0U);
    const std::vector<std::uint8_t> scope = endpoint_scope(2U, device_function);
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        acpi_dma::kDmarFlagIntrRemap | acpi_dma::kDmarFlagDmaCtrlPlatformOptIn,
        {make_drhd(0U, 0xFED90000U, false, {scope}),
            make_rmrr(0U, 0x10000000U, 0x10001000U, {scope}),
            make_atsr(0U, false, {scope})});

    acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "valid DMAR parses");
    if (!result) {
        return;
    }

    const acpi_dma::DmarTable& dmar = result.value();
    check(dmar.header.signature_string() == "DMAR", "DMAR signature");
    check(dmar.physical_address_width() == 48U, "DMAR HAW decodes to 48 bits");
    check(dmar.intr_remap(), "INTR_REMAP flag");
    check(!dmar.x2apic_opt_out(), "X2APIC_OPT_OUT clear");
    check(dmar.dma_ctrl_platform_opt_in(), "DMA control opt-in flag");
    check(dmar.drhds.size() == 1U, "one DRHD");
    check(dmar.drhds[0].device_scopes.size() == 1U, "one DRHD scope");
    check(
        dmar.drhds[0].device_scopes[0].primary_bdf().value_or(0U) == bdf,
        "device scope BDF path");
    check(dmar.rmrr.size() == 1U && dmar.atsr.size() == 1U, "RMRR and ATSR parsed");

    const acpi_dma::AuditReport report = acpi_dma::audit_dmar(
        dmar,
        safe_memory_map(),
        acpi_dma::PciInventory{{0U, bdf, "test endpoint"}});
    check(report.ok(), "valid DMAR passes policy audit");
}

void test_valid_ivrs()
{
    const std::uint16_t bdf = acpi_dma::make_bdf(3U, 1U, 0U);
    const std::vector<std::uint8_t> entries = concatenate({
        ivhd_select(bdf),
        ivhd_range(acpi_dma::make_bdf(4U, 0U, 0U), acpi_dma::make_bdf(4U, 2U, 0U)),
        ivhd_alias(acpi_dma::make_bdf(5U, 0U, 0U), acpi_dma::make_bdf(5U, 1U, 0U)),
        ivhd_extended(acpi_dma::make_bdf(6U, 0U, 0U), 0x12345678U)});
    const std::uint32_t info = static_cast<std::uint32_t>(48U << 8U);
    const std::vector<std::uint8_t> table = make_ivrs(
        info,
        {make_ivhd(0x11U, acpi_dma::make_bdf(0U, 0U, 0U), 0xFEB00000U, 0U, entries, 0x55U),
            make_ivmd(
                0x21U,
                bdf,
                0x10000000U,
                acpi_dma::kPageSize)});

    acpi_dma::Result<acpi_dma::IvrsTable> result = acpi_dma::parse_ivrs(table);
    check_ok(result, "valid IVRS parses");
    if (!result) {
        return;
    }

    const acpi_dma::IvrsTable& ivrs = result.value();
    check(ivrs.header.signature_string() == "IVRS", "IVRS signature");
    check(ivrs.info.physical_address_width() == 48U, "IVRS PASize");
    check(ivrs.ivhds.size() == 1U, "one IVHD");
    check(ivrs.ivhds[0].entries.size() == 4U, "four logical IVHD entries");
    check(ivrs.ivhds[0].entries[1].is_range(), "IVHD range parsed");
    check(
        ivrs.ivhds[0].entries[1].range_end_device_id
            == acpi_dma::make_bdf(4U, 2U, 0U),
        "IVHD range end");
    check(ivrs.ivhds[0].has_extended_feature_reporting, "IVHD 0x11 EFR");
    check(ivrs.ivmds.size() == 1U && !ivrs.ivmds[0].address_overflow, "IVMD parsed");

    const acpi_dma::AuditReport report = acpi_dma::audit_ivrs(
        ivrs,
        safe_memory_map(),
        acpi_dma::PciInventory{{0U, bdf, "test endpoint"}});
    check(report.ok(), "valid IVRS passes policy audit");
}

void test_checksum_tamper()
{
    std::vector<std::uint8_t> table = make_dmar(
        47U,
        1U,
        {make_drhd(0U, 0xFED90000U, true, {})});
    table[40U] = static_cast<std::uint8_t>(table[40U] ^ 0x5AU);
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::ChecksumMismatch,
        "checksum tamper is rejected");
}

void test_truncated_subtable()
{
    const std::vector<std::uint8_t> table = make_dmar(47U, 0U, {});
    std::vector<std::uint8_t> truncated = table;
    truncated.push_back(0U);
    truncated.push_back(0U);
    const std::uint32_t new_length = static_cast<std::uint32_t>(truncated.size());
    write_u32(truncated, 4U, new_length);
    truncated[9U] = 0U;
    std::uint8_t sum = 0U;
    for (const std::uint8_t byte : truncated) {
        sum = static_cast<std::uint8_t>(sum + byte);
    }
    truncated[9U] = static_cast<std::uint8_t>(0U - sum);

    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(truncated);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::TrailingBytes,
        "dangling top-level bytes are rejected");
}

void test_short_subtable()
{
    std::vector<std::uint8_t> short_drhd(4U, 0U);
    short_drhd[0U] = 0U;
    write_u16(short_drhd, 2U, 4U);
    const std::vector<std::uint8_t> table = make_dmar(47U, 0U, {short_drhd});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::SubtableLengthTooSmall,
        "subtable shorter than its fixed header is rejected");
}

void test_missing_hardware_unit()
{
    const std::vector<std::uint8_t> table = make_dmar(47U, 0U, {});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::MissingHardwareUnit,
        "DMAR without DRHD is rejected");

    const std::vector<std::uint8_t> ivrs = make_ivrs(
        static_cast<std::uint32_t>(48U << 8U),
        {make_ivmd(0x20U, 0U, 0x10000000U, acpi_dma::kPageSize)});
    const acpi_dma::Result<acpi_dma::IvrsTable> ivrs_result = acpi_dma::parse_ivrs(ivrs);
    check(
        !ivrs_result && ivrs_result.error().code == acpi_dma::ErrorCode::MissingHardwareUnit,
        "IVRS without IVHD is rejected");
}

void test_subtable_out_of_bounds()
{
    std::vector<std::uint8_t> bad_rmrr(8U, 0U);
    bad_rmrr[0U] = 1U;
    write_u16(bad_rmrr, 2U, 0xFFFFU);
    const std::vector<std::uint8_t> table = make_dmar(47U, 0U, {bad_rmrr});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::SubtableOutOfBounds,
        "subtable beyond declared table length is rejected");
}

void test_malformed_endpoint_scope()
{
    const std::vector<std::uint8_t> empty_path_scope =
        make_scope(acpi_dma::kDmarDeviceScopeEndpoint, 0U, {});
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, false, {empty_path_scope})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::InvalidDeviceScopePath,
        "endpoint scope without one path element is rejected");
}

void test_drhd_alignment()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90100U, true, {})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::InvalidDrhdAlignment,
        "misaligned DRHD base is rejected");
}

void test_duplicate_include_all()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_drhd(0U, 0xFED91000U, true, {})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check(
        !result && result.error().code == acpi_dma::ErrorCode::DuplicateIncludePciAll,
        "duplicate INCLUDE_PCI_ALL is rejected");
}

void test_include_all_is_per_segment()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_drhd(1U, 0xFED91000U, true, {})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "INCLUDE_PCI_ALL may be used once per PCI segment");
}

void test_include_all_with_explicit_scope()
{
    const std::uint16_t explicit_bdf = acpi_dma::make_bdf(1U, 2U, 0U);
    const std::uint8_t device_function = static_cast<std::uint8_t>(2U << 3U);
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_drhd(0U, 0xFED91000U, false, {endpoint_scope(1U, device_function)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "INCLUDE_PCI_ALL with an explicit sibling scope parses");
    if (!result) {
        return;
    }

    const acpi_dma::PciInventory devices{
        {0U, explicit_bdf, "explicit device"},
        {0U, acpi_dma::make_bdf(3U, 0U, 0U), "catch-all device"}};
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), acpi_dma::MemoryMap{}, devices);
    check(report.ok(), "explicit scope overrides INCLUDE_PCI_ALL without conflict");
}

void test_rmrr_kernel_overlap()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(0U, 0x00200000U, 0x00201000U, {endpoint_scope(0U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "DMAR with malicious RMRR parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), safe_memory_map());
    check(report.blocked(), "RMRR over kernel RAM is blocked");
    check(has_code(report, acpi_dma::AuditCode::RmrrOverlapsKernel), "kernel overlap finding");
}

void test_rmrr_conventional_overlap_and_alignment()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(0U, 0x02000001U, 0x02002000U, {endpoint_scope(0U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "DMAR with unsafe RMRR parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), safe_memory_map());
    check(has_code(report, acpi_dma::AuditCode::RmrrUnaligned), "RMRR alignment finding");
    check(
        has_code(report, acpi_dma::AuditCode::RmrrOverlapsConventionalRam),
        "RMRR conventional-RAM overlap finding");
}

void test_rmrr_empty_and_unreserved()
{
    const std::vector<std::uint8_t> empty_table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(0U, 0x10001000U, 0x10000000U, {endpoint_scope(0U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> empty_result =
        acpi_dma::parse_dmar(empty_table);
    check_ok(empty_result, "DMAR with base >= limit RMRR parses structurally");
    if (empty_result) {
        const acpi_dma::AuditReport report =
            acpi_dma::audit_dmar(empty_result.value(), safe_memory_map());
        check(has_code(report, acpi_dma::AuditCode::RmrrEmpty), "RMRR base >= limit finding");
    }

    const std::vector<std::uint8_t> unreserved_table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(0U, 0x20000000U, 0x20001000U, {endpoint_scope(0U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> unreserved_result =
        acpi_dma::parse_dmar(unreserved_table);
    check_ok(unreserved_result, "DMAR with uncovered RMRR parses structurally");
    if (unreserved_result) {
        const acpi_dma::AuditReport report =
            acpi_dma::audit_dmar(unreserved_result.value(), safe_memory_map());
        check(
            has_code(report, acpi_dma::AuditCode::RmrrNotFirmwareReserved),
            "RMRR outside firmware-reserved memory finding");
    }
}

void test_ivmd_address_overflow()
{
    const std::uint32_t info = static_cast<std::uint32_t>(48U << 8U);
    const std::vector<std::uint8_t> table = make_ivrs(
        info,
        {make_ivhd(0x11U, 0U, 0xFEB00000U, 0U, {ivhd_select(0U)}, 0U),
            make_ivmd(0x20U, 0U, 0xFFFFFFFFFFFFF000ULL, 0x2000U)});
    const acpi_dma::Result<acpi_dma::IvrsTable> result = acpi_dma::parse_ivrs(table);
    check_ok(result, "IVRS with wrapping IVMD parses structurally");
    if (!result) {
        return;
    }
    check(result.value().ivmds[0].address_overflow, "IVMD overflow is recorded");
    const acpi_dma::AuditReport report =
        acpi_dma::audit_ivrs(result.value(), safe_memory_map());
    check(report.blocked(), "wrapping IVMD is blocked");
    check(
        has_code(report, acpi_dma::AuditCode::IvmdAddressOverflow),
        "IVMD address-overflow finding");
}

void test_ivmd_policy()
{
    const std::uint32_t info = static_cast<std::uint32_t>(48U << 8U);
    const std::vector<std::uint8_t> table = make_ivrs(
        info,
        {make_ivhd(0x11U, 0U, 0xFEB00000U, 0U, {ivhd_select(0U)}, 0U),
            make_ivmd(0x21U, 0U, 0x00200001U, 0x1000U)});
    const acpi_dma::Result<acpi_dma::IvrsTable> result = acpi_dma::parse_ivrs(table);
    check_ok(result, "IVRS with unsafe IVMD parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_ivrs(result.value(), safe_memory_map());
    check(
        has_code(report, acpi_dma::AuditCode::IvmdUnaligned),
        "IVMD alignment finding");
    check(
        has_code(report, acpi_dma::AuditCode::IvmdOverlapsKernel),
        "IVMD kernel overlap finding");
}

void test_bdf_conflict()
{
    const std::uint16_t bdf = acpi_dma::make_bdf(7U, 2U, 0U);
    const std::uint32_t info = static_cast<std::uint32_t>(48U << 8U);
    const std::vector<std::uint8_t> table = make_ivrs(
        info,
        {make_ivhd(0x10U, 0U, 0xFEB00000U, 0U, {ivhd_select(bdf)}, 0U),
            make_ivhd(0x40U, 1U, 0xFEB01000U, 0U, {ivhd_select(bdf)}, 0U)});
    const acpi_dma::Result<acpi_dma::IvrsTable> result = acpi_dma::parse_ivrs(table);
    check_ok(result, "IVRS with conflicting BDF parsers structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_ivrs(result.value(), safe_memory_map());
    check(report.blocked(), "conflicting BDF ownership is blocked");
    check(
        has_code(report, acpi_dma::AuditCode::BdfOwnershipConflict),
        "BDF ownership conflict finding");

    acpi_dma::AuditOptions relaxed;
    relaxed.reject_bdf_ownership_conflicts = false;
    const acpi_dma::AuditReport relaxed_report = acpi_dma::audit_ivrs(
        result.value(),
        safe_memory_map(),
        acpi_dma::PciInventory{{0U, bdf, "conflicting device"}},
        relaxed);
    check(relaxed_report.ok(), "BDF-conflict audit can be explicitly relaxed");
}

void test_drhd_bdf_conflict()
{
    const std::uint8_t device_function = static_cast<std::uint8_t>(4U << 3U);
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, false, {endpoint_scope(0U, device_function)}),
            make_drhd(0U, 0xFED91000U, false, {endpoint_scope(0U, device_function)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "DMAR with conflicting DRHD scopes parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), acpi_dma::MemoryMap{});
    check(
        has_code(report, acpi_dma::AuditCode::BdfOwnershipConflict),
        "DRHD BDF ownership conflict finding");
}

void test_orphan_segment()
{
    const std::vector<std::uint8_t> table = make_dmar(
        47U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(2U, 0x10000000U, 0x10001000U, {endpoint_scope(2U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "DMAR with orphan segment parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), safe_memory_map());
    check(
        has_code(report, acpi_dma::AuditCode::OrphanPcieSegment),
        "orphan PCIe segment finding");
}

void test_out_of_width()
{
    const std::uint64_t out_of_width = 0x0001000000000000ULL;
    const std::vector<std::uint8_t> table = make_dmar(
        39U,
        0U,
        {make_drhd(0U, 0xFED90000U, true, {}),
            make_rmrr(
                0U,
                out_of_width,
                out_of_width + acpi_dma::kPageSize,
                {endpoint_scope(0U, 0U)})});
    const acpi_dma::Result<acpi_dma::DmarTable> result = acpi_dma::parse_dmar(table);
    check_ok(result, "DMAR with out-of-width RMRR parses structurally");
    if (!result) {
        return;
    }
    const acpi_dma::AuditReport report =
        acpi_dma::audit_dmar(result.value(), acpi_dma::MemoryMap{});
    check(
        has_code(report, acpi_dma::AuditCode::RmrrOutOfWidth),
        "RMRR beyond 40-bit physical width finding");
}

void test_ivhd_entry_kinds()
{
    const std::uint32_t info = static_cast<std::uint32_t>(52U << 8U);
    const std::vector<std::uint8_t> entries = concatenate({
        ivhd_range(acpi_dma::make_bdf(8U, 0U, 0U), acpi_dma::make_bdf(8U, 4U, 0U)),
        ivhd_alias(acpi_dma::make_bdf(9U, 0U, 0U), acpi_dma::make_bdf(9U, 1U, 0U)),
        ivhd_extended(acpi_dma::make_bdf(10U, 0U, 0U), 0xA5A5U)});
    const std::vector<std::uint8_t> table = make_ivrs(
        info,
        {make_ivhd(0x10U, 0U, 0xFEB00000U, 0U, entries, 0U),
            make_ivhd(0x40U, 1U, 0xFEB01000U, 1U, {}, 0U)});
    const acpi_dma::Result<acpi_dma::IvrsTable> result = acpi_dma::parse_ivrs(table);
    check_ok(result, "IVHD 0x10 and 0x40 parse");
    if (!result) {
        return;
    }
    check(result.value().ivhds.size() == 2U, "two IVHD types");
    check(
        result.value().ivhds[1].has_extended_feature_reporting,
        "IVHD 0x40 has a 40-byte extended header");
    check(
        result.value().ivhds[0].entries[0].kind() == acpi_dma::IvhdEntryKind::RangeStart,
        "range entry kind");
    check(
        result.value().ivhds[0].entries[1].kind() == acpi_dma::IvhdEntryKind::AliasSelect,
        "alias entry kind");
    check(
        result.value().ivhds[0].entries[2].kind() == acpi_dma::IvhdEntryKind::ExtendedSelect,
        "extended entry kind");
}

} // namespace

int main()
{
    test_valid_dmar();
    test_valid_ivrs();
    test_checksum_tamper();
    test_truncated_subtable();
    test_short_subtable();
    test_missing_hardware_unit();
    test_subtable_out_of_bounds();
    test_malformed_endpoint_scope();
    test_drhd_alignment();
    test_duplicate_include_all();
    test_include_all_is_per_segment();
    test_include_all_with_explicit_scope();
    test_rmrr_kernel_overlap();
    test_rmrr_conventional_overlap_and_alignment();
    test_rmrr_empty_and_unreserved();
    test_ivmd_address_overflow();
    test_ivmd_policy();
    test_bdf_conflict();
    test_drhd_bdf_conflict();
    test_orphan_segment();
    test_out_of_width();
    test_ivhd_entry_kinds();

    if (failures != 0) {
        std::cerr << failures << " test(s) failed\n";
        return 1;
    }
    std::cout << "all acpi_dma tests passed\n";
    return 0;
}
