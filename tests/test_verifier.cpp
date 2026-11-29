// Self-contained unit tests for the acpivfy library. No external framework.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <variant>
#include <vector>

#include "acpivfy/acpivfy.hpp"
#include "table_builder.hpp"

using acpivfy::Code;
using acpivfy::DmarTable;
using acpivfy::IvrsTable;
using acpivfy::MemType;
using acpivfy::MemoryMap;
using acpivfy::Report;
using acpivfy::SdevTable;
using acpivfy::TableKind;
using acpivfy::Tpm2Table;
using acpivfy::VerifyAcpiTable;
using acpivfy::VerifyOptions;

namespace {

int g_failures = 0;
int g_checks = 0;

void Check(bool condition, const std::string& name) {
    ++g_checks;
    if (condition) {
        std::printf("  [PASS] %s\n", name.c_str());
    } else {
        ++g_failures;
        std::printf("  [FAIL] %s\n", name.c_str());
    }
}

bool HasCode(const Report& report, Code code) { return report.Has(code); }

MemoryMap BuildMemoryMap() {
    MemoryMap map;
    std::string error;
    Check(map.AddRegion(0x00000000ULL, 0x60000000ULL, MemType::kUsableRam,
                        &error),
          "memory map: usable RAM region");
    Check(map.AddRegion(0x60000000ULL, 0x00400000ULL,
                        MemType::kKernelImage, &error),
          "memory map: kernel image region");
    Check(map.AddRegion(0x60400000ULL, 0x00100000ULL, MemType::kReserved,
                        &error),
          "memory map: reserved region");
    Check(map.AddRegion(0x60500000ULL, 0x00100000ULL,
                        MemType::kAcpiReclaimable, &error),
          "memory map: ACPI reclaimable region");
    Check(map.AddRegion(0x80000000ULL, 0x00100000ULL, MemType::kReserved,
                        &error),
          "memory map: RMRR reserved region");
    Check(map.AddRegion(0x90000000ULL, 0x00100000ULL, MemType::kMmio,
                        &error),
          "memory map: IVMD/MMIO region");
    Check(map.AddRegion(0xFED00000ULL, 0x00100000ULL, MemType::kMmio,
                        &error),
          "memory map: IOMMU/TPM MMIO region");
    return map;
}

VerifyOptions OptionsFor(const MemoryMap& map) {
    VerifyOptions options;
    options.memory_map = &map;
    return options;
}

void TestValidTables(const MemoryMap& map) {
    std::puts("[valid] all four tables verify cleanly");
    const VerifyOptions options = OptionsFor(map);

    auto dmar = testutil::BuildValidDmar();
    auto dmar_result = VerifyAcpiTable(dmar.Data(), dmar.Size(), options);
    Check(dmar_result.kind == TableKind::kDmar, "DMAR signature detected");
    Check(dmar_result.Ok(), "DMAR valid table has no errors");
    const auto* dmar_table = std::get_if<DmarTable>(&dmar_result.table);
    Check(dmar_table != nullptr && dmar_table->intr_remap &&
              !dmar_table->x2apic_opt_out &&
              dmar_table->host_address_width == 39U &&
              dmar_table->drhd.size() == 1U &&
              dmar_table->rmrr.size() == 1U &&
              dmar_table->atsr.size() == 1U &&
              dmar_table->rhsa.size() == 1U &&
              dmar_table->drhd[0].scopes.empty() &&
              dmar_table->rmrr[0].scopes.size() == 1U &&
              dmar_table->rmrr[0].scopes[0].paths[0].device == 5U,
          "DMAR structures and Device Scope path decoded");

    auto ivrs = testutil::BuildValidIvrs();
    auto ivrs_result = VerifyAcpiTable(ivrs.Data(), ivrs.Size(), options);
    Check(ivrs_result.kind == TableKind::kIvrs, "IVRS signature detected");
    Check(ivrs_result.Ok(), "IVRS valid table has no errors");
    const auto* ivrs_table = std::get_if<IvrsTable>(&ivrs_result.table);
    Check(ivrs_table != nullptr && ivrs_table->efr_supported &&
              ivrs_table->ivhd.size() == 1U &&
              ivrs_table->ivhd[0].type == 0x10U &&
              ivrs_table->ivhd[0].entries.size() == 2U &&
              ivrs_table->ivmd.size() == 1U &&
              ivrs_table->ivmd[0].type == 0x20U,
          "IVRS IVHD/IVMD blocks and device entries decoded");

    auto tpm2 = testutil::BuildValidTpm2();
    auto tpm2_result = VerifyAcpiTable(tpm2.Data(), tpm2.Size(), options);
    Check(tpm2_result.kind == TableKind::kTpm2, "TPM2 signature detected");
    Check(tpm2_result.Ok(), "TPM2 valid table has no errors");
    const auto* tpm_table = std::get_if<Tpm2Table>(&tpm2_result.table);
    Check(tpm_table != nullptr && tpm_table->has_log_area &&
              tpm_table->start_method == 7U &&
              tpm_table->control_area == 0xFED40000U &&
              tpm_table->log_area_start == 0xFED50000ULL,
          "TPM2 control area and LAML/LASA log area decoded");

    auto sdev = testutil::BuildValidSdev();
    auto sdev_result = VerifyAcpiTable(sdev.Data(), sdev.Size(), options);
    Check(sdev_result.kind == TableKind::kSdev, "SDEV signature detected");
    Check(sdev_result.Ok(), "SDEV valid table has no errors");
    const auto* sdev_table = std::get_if<SdevTable>(&sdev_result.table);
    Check(sdev_table != nullptr &&
              sdev_table->acpi_devices.size() == 1U &&
              sdev_table->pci_endpoints.size() == 1U &&
              sdev_table->acpi_devices[0].device_identifier == "\\_SB",
          "SDEV ACPI namespace and PCIe endpoint entries decoded");
}

void TestDmarAttacks(const MemoryMap& map) {
    std::puts("[DMAR] RMRR injection, flag downgrade and DRHD rules");
    const VerifyOptions options = OptionsFor(map);

    auto injected = testutil::BuildValidDmar();
    injected.Put64(80U, 0x20000000ULL);
    injected.Put64(88U, 0x20000FFFULL);  // One page, fully inside RAM.
    injected.Finalize();
    auto injected_result =
        VerifyAcpiTable(injected.Data(), injected.Size(), options);
    Check(HasCode(injected_result.report, Code::kRangeRamOverlap),
          "RMRR overlapping Usable RAM is rejected (DMA injection)");

    auto kernel = testutil::BuildValidDmar();
    kernel.Put64(80U, 0x60000000ULL);
    kernel.Put64(88U, 0x60000FFFULL);  // One page inside the kernel image.
    kernel.Finalize();
    auto kernel_result =
        VerifyAcpiTable(kernel.Data(), kernel.Size(), options);
    Check(HasCode(kernel_result.report, Code::kRangeKernelOverlap),
          "RMRR overlapping kernel memory is rejected");

    auto bad_range = testutil::BuildValidDmar();
    bad_range.Put64(80U, 0x80001000ULL);
    bad_range.Put64(88U, 0x80000FFFULL);
    bad_range.Finalize();
    auto bad_range_result =
        VerifyAcpiTable(bad_range.Data(), bad_range.Size(), options);
    Check(HasCode(bad_range_result.report, Code::kRangeBad),
          "RMRR Base greater than Limit is rejected");

    auto unaligned = testutil::BuildValidDmar();
    unaligned.Put64(80U, 0x80000040ULL);  // Misaligned base.
    unaligned.Finalize();
    auto unaligned_result =
        VerifyAcpiTable(unaligned.Data(), unaligned.Size(), options);
    Check(HasCode(unaligned_result.report, Code::kRangeUnaligned),
          "RMRR without 4 KiB alignment is rejected");

    auto no_ir = testutil::BuildValidDmar();
    no_ir.Put8(37, 0);
    no_ir.Finalize();
    auto no_ir_result = VerifyAcpiTable(no_ir.Data(), no_ir.Size(), options);
    Check(HasCode(no_ir_result.report, Code::kIntrRemapDisabled),
          "Missing INTR_REMAP raises a downgrade warning");
    Check(no_ir_result.report.ErrorCount() == 0U,
          "INTR_REMAP warning alone does not fail the table");

    auto opt_out = testutil::BuildValidDmar();
    opt_out.Put8(37, 0x3);
    opt_out.Finalize();
    auto opt_out_result =
        VerifyAcpiTable(opt_out.Data(), opt_out.Size(), options);
    Check(HasCode(opt_out_result.report, Code::kX2apicOptOutSet),
          "X2APIC_OPT_OUT set raises a downgrade warning");

    auto drhd_ram = testutil::BuildValidDmar();
    drhd_ram.Put64(56U, 0x20001000ULL);
    drhd_ram.Finalize();
    auto drhd_ram_result =
        VerifyAcpiTable(drhd_ram.Data(), drhd_ram.Size(), options);
    Check(HasCode(drhd_ram_result.report, Code::kDrhdBadBase),
          "DRHD base aliasing RAM is rejected");

    auto drhd_gap = testutil::BuildValidDmar();
    drhd_gap.Put64(56U, 0x70000000ULL);
    drhd_gap.Finalize();
    auto drhd_gap_result =
        VerifyAcpiTable(drhd_gap.Data(), drhd_gap.Size(), options);
    Check(HasCode(drhd_gap_result.report, Code::kDrhdNotMmio),
          "DRHD base outside every MMIO region is rejected");

    testutil::TableBuilder duplicate{"DMAR"};
    duplicate.Fill(48U);
    duplicate.Put8(37, 0x1);
    for (int index = 0; index < 2; ++index) {
        const std::size_t start = duplicate.Size();
        duplicate.Append16(0);
        duplicate.Append16(16);
        duplicate.Append8(0x1);
        duplicate.Append8(0);
        duplicate.Append16(0);
        duplicate.Append64(0xFED90000ULL +
                          static_cast<std::uint64_t>(index) * 0x1000ULL);
        duplicate.Put16(start + 2, 16);
    }
    duplicate.Finalize();
    auto duplicate_result =
        VerifyAcpiTable(duplicate.Data(), duplicate.Size(), options);
    Check(HasCode(duplicate_result.report,
                  Code::kDrhdDuplicateIncludeAll),
          "Duplicate INCLUDE_PCI_ALL DRHD is rejected");

    auto bad_path = testutil::BuildValidDmar();
    bad_path.Put8(100U, 32);  // RMRR scope PCI path device byte.
    bad_path.Finalize();
    auto bad_path_result =
        VerifyAcpiTable(bad_path.Data(), bad_path.Size(), options);
    Check(HasCode(bad_path_result.report, Code::kScopeBadPath),
          "Out-of-range PCI Device Scope path is rejected");
}

void TestIvrsAttacks(const MemoryMap& map) {
    std::puts("[IVRS] IVMD Usable RAM injection and framing");
    const VerifyOptions options = OptionsFor(map);
    const std::size_t ivmd = 76U;

    auto injected = testutil::BuildValidIvrs();
    injected.Put64(ivmd + 16U, 0x30000000ULL);
    injected.Finalize();
    auto injected_result =
        VerifyAcpiTable(injected.Data(), injected.Size(), options);
    Check(HasCode(injected_result.report, Code::kIvmdRamOverlap),
          "IVMD overlapping Usable RAM is rejected (DMA injection)");

    auto kernel = testutil::BuildValidIvrs();
    kernel.Put64(ivmd + 16U, 0x60000000ULL);
    kernel.Finalize();
    auto kernel_result =
        VerifyAcpiTable(kernel.Data(), kernel.Size(), options);
    Check(HasCode(kernel_result.report, Code::kIvmdKernelOverlap),
          "IVMD overlapping kernel memory is rejected");

    auto unaligned = testutil::BuildValidIvrs();
    unaligned.Put64(ivmd + 16U, 0x90000040ULL);
    unaligned.Finalize();
    auto unaligned_result =
        VerifyAcpiTable(unaligned.Data(), unaligned.Size(), options);
    Check(HasCode(unaligned_result.report, Code::kIvmdBadAlignment),
          "Unaligned IVMD region is rejected");

    auto overflow = testutil::BuildValidIvrs();
    overflow.Put64(ivmd + 24U, 0xFFFFFFFFFFFFFFFFULL);
    overflow.Finalize();
    auto overflow_result =
        VerifyAcpiTable(overflow.Data(), overflow.Size(), options);
    Check(HasCode(overflow_result.report, Code::kIvmdBadRange),
          "IVMD length integer overflow is rejected");

    auto zero_length = testutil::BuildValidIvrs();
    zero_length.Put64(ivmd + 24U, 0ULL);
    zero_length.Finalize();
    auto zero_length_result =
        VerifyAcpiTable(zero_length.Data(), zero_length.Size(), options);
    Check(HasCode(zero_length_result.report, Code::kIvmdBadRange),
          "IVMD zero-length region is rejected");

    auto bad_entry = testutil::BuildValidIvrs();
    bad_entry.Put8(68U, 0x77);
    bad_entry.Finalize();
    auto bad_entry_result =
        VerifyAcpiTable(bad_entry.Data(), bad_entry.Size(), options);
    Check(HasCode(bad_entry_result.report, Code::kIvhdBadEntryType),
          "Reserved IVHD device entry type is rejected");
}

void TestTpm2Attacks(const MemoryMap& map) {
    std::puts("[TPM2] start method, control area and log area rules");
    const VerifyOptions options = OptionsFor(map);

    auto bad_method = testutil::BuildValidTpm2();
    bad_method.Put32(44, 0xDEADBEEFU);
    bad_method.Finalize();
    auto bad_method_result =
        VerifyAcpiTable(bad_method.Data(), bad_method.Size(), options);
    Check(HasCode(bad_method_result.report, Code::kTpm2BadStartMethod),
          "Illegal TPM2 Start Method is rejected");

    auto control_ram = testutil::BuildValidTpm2();
    control_ram.Put32(40, 0x20000000U);
    control_ram.Finalize();
    auto control_ram_result =
        VerifyAcpiTable(control_ram.Data(), control_ram.Size(), options);
    Check(HasCode(control_ram_result.report, Code::kTpm2ControlRam),
          "TPM2 Control Area pointing to Usable RAM is rejected");

    auto control_zero = testutil::BuildValidTpm2();
    control_zero.Put32(40, 0U);
    control_zero.Finalize();
    auto control_zero_result =
        VerifyAcpiTable(control_zero.Data(), control_zero.Size(), options);
    Check(HasCode(control_zero_result.report, Code::kTpm2ControlZero),
          "Zero TPM2 Control Area address is rejected");

    auto log_ram = testutil::BuildValidTpm2();
    log_ram.Put64(54, 0x30000000ULL);
    log_ram.Finalize();
    auto log_ram_result =
        VerifyAcpiTable(log_ram.Data(), log_ram.Size(), options);
    Check(HasCode(log_ram_result.report, Code::kTpm2LogRam),
          "TPM2 LASA log area in Usable RAM is rejected");

    auto log_overflow = testutil::BuildValidTpm2();
    log_overflow.Put64(54, 0xFFFFFFFFFF000000ULL);
    log_overflow.Put32(50, 0x00002000U);
    log_overflow.Finalize();
    auto log_overflow_result =
        VerifyAcpiTable(log_overflow.Data(), log_overflow.Size(), options);
    Check(HasCode(log_overflow_result.report, Code::kTpm2LogOutOfBounds),
          "TPM2 log area crossing the physical address limit is rejected");

    auto control_bounds = testutil::BuildValidTpm2();
    control_bounds.Put32(40, 0xFFFFFFFFU);
    control_bounds.Finalize();
    VerifyOptions low_cap = options;
    low_cap.max_physical_address = 0x10000000ULL;
    auto control_bounds_result = VerifyAcpiTable(
        control_bounds.Data(), control_bounds.Size(), low_cap);
    Check(HasCode(control_bounds_result.report,
                  Code::kTpm2ControlOutOfBounds),
          "TPM2 Control Area above the physical address cap is rejected");

    auto laml_without_lasa = testutil::BuildValidTpm2();
    laml_without_lasa.Put64(54, 0ULL);
    laml_without_lasa.Finalize();
    auto laml_result =
        VerifyAcpiTable(laml_without_lasa.Data(),
                        laml_without_lasa.Size(), options);
    Check(HasCode(laml_result.report, Code::kTpm2LogLamlWithoutLasa),
          "LAML without LASA is rejected");

    // Optional log area partially present (table ends between LAML/LASA).
    auto short_log = testutil::BuildValidTpm2();
    short_log.Truncate(56U);
    short_log.Finalize();
    auto short_log_result =
        VerifyAcpiTable(short_log.Data(), short_log.Size(), options);
    Check(HasCode(short_log_result.report, Code::kTpm2LogTruncated),
          "Truncated TPM2 optional log area is reported");
}

void TestSdevAttacks(const MemoryMap& map) {
    std::puts("[SDEV] entry framing and PCIe path validation");
    const VerifyOptions options = OptionsFor(map);

    auto bad_device = testutil::BuildValidSdev();
    bad_device.Put8(58U, 32);  // PCIe endpoint start device.
    bad_device.Finalize();
    auto bad_device_result =
        VerifyAcpiTable(bad_device.Data(), bad_device.Size(), options);
    Check(HasCode(bad_device_result.report, Code::kSdevBadDevice),
          "SDEV PCIe device number above 31 is rejected");

    auto bad_function = testutil::BuildValidSdev();
    bad_function.Put8(59U, 8);  // PCIe endpoint start function.
    bad_function.Finalize();
    auto bad_function_result =
        VerifyAcpiTable(bad_function.Data(), bad_function.Size(), options);
    Check(HasCode(bad_function_result.report, Code::kSdevBadFunction),
          "SDEV PCIe function number above 7 is rejected");

    auto bad_bus = testutil::BuildValidSdev();
    bad_bus.Put8(57U, 2);  // Start bus forced above the end bus.
    bad_bus.Put8(60U, 0);
    bad_bus.Finalize();
    auto bad_bus_result =
        VerifyAcpiTable(bad_bus.Data(), bad_bus.Size(), options);
    Check(HasCode(bad_bus_result.report, Code::kSdevBadBus),
          "SDEV inverted PCIe bus range is rejected");

    // Vendor data length larger than the entry itself.
    auto vendor_overflow = testutil::BuildValidSdev();
    vendor_overflow.Put16(63U, 0xFFFFU);
    vendor_overflow.Finalize();
    auto vendor_result = VerifyAcpiTable(vendor_overflow.Data(),
                                         vendor_overflow.Size(), options);
    Check(HasCode(vendor_result.report, Code::kSdevEntryOverflow),
          "SDEV vendor data overrun is rejected");

    // Zero-length variable entry must terminate instead of looping.
    testutil::TableBuilder zero_length{"SDEV"};
    zero_length.Fill(40U);
    zero_length.Append8(1);
    zero_length.Append8(0);
    zero_length.Append16(0);  // Length = 0.
    zero_length.Finalize();
    auto zero_result = VerifyAcpiTable(zero_length.Data(),
                                       zero_length.Size(), options);
    Check(HasCode(zero_result.report, Code::kSdevZeroLength),
          "SDEV Length=0 entry is rejected without looping");
}

void TestFramingAndChecksum(const MemoryMap& map) {
    std::puts("[framing] Length=0, truncated tables and bad checksums");
    const VerifyOptions options = OptionsFor(map);

    // DMAR variable structure with Length=0.
    auto dmar_zero = testutil::BuildValidDmar();
    dmar_zero.Put16(50U, 0U);
    dmar_zero.Finalize();
    auto dmar_zero_result =
        VerifyAcpiTable(dmar_zero.Data(), dmar_zero.Size(), options);
    Check(HasCode(dmar_zero_result.report, Code::kDmarZeroLength),
          "DMAR variable structure Length=0 is rejected without looping");

    // DMAR structure length points beyond the table image.
    auto dmar_overrun = testutil::BuildValidDmar();
    dmar_overrun.Put16(50U, 0xFFFFU);
    dmar_overrun.Finalize();
    auto dmar_overrun_result =
        VerifyAcpiTable(dmar_overrun.Data(), dmar_overrun.Size(), options);
    Check(HasCode(dmar_overrun_result.report, Code::kDmarEntryOverflow),
          "DMAR structure overrun is rejected");

    // Image physically truncated before the declared Length is repaired.
    auto truncated = testutil::BuildValidDmar();
    truncated.Truncate(52U);
    auto truncated_result =
        VerifyAcpiTable(truncated.Data(), truncated.Size(), options);
    Check(HasCode(truncated_result.report, Code::kSdtBadLength),
          "Truncated table image is rejected via Length boundary check");

    // Image shorter than the SDT header.
    const std::uint8_t tiny[] = {'D', 'M', 'A', 'R'};
    auto tiny_result = VerifyAcpiTable(tiny, sizeof(tiny), options);
    Check(HasCode(tiny_result.report, Code::kSdtTruncated),
          "Sub-header table image is rejected");

    // Corrupted checksum on an otherwise valid table.
    auto corrupt = testutil::BuildValidDmar();
    corrupt.CorruptChecksum();
    auto corrupt_result =
        VerifyAcpiTable(corrupt.Data(), corrupt.Size(), options);
    Check(HasCode(corrupt_result.report, Code::kSdtBadChecksum),
          "Corrupted ACPI checksum is rejected");

    // Length field smaller than the mandatory 36-byte header.
    auto short_header = testutil::BuildValidDmar();
    short_header.Put32(4, 20U);
    auto short_header_result =
        VerifyAcpiTable(short_header.Data(), short_header.Size(), options);
    Check(HasCode(short_header_result.report, Code::kSdtBadLength),
          "SDT Length below 36 bytes is rejected");

    // Unknown signature.
    testutil::TableBuilder unknown{"XXXX"};
    unknown.Fill(48U);
    unknown.Finalize();
    auto unknown_result =
        VerifyAcpiTable(unknown.Data(), unknown.Size(), options);
    Check(HasCode(unknown_result.report, Code::kUnknownTable),
          "Unsupported table signature is rejected");

    // IVRS zero-length block and IVHD device entry overrun.
    auto ivrs_zero = testutil::BuildValidIvrs();
    ivrs_zero.Put16(50U, 0U);
    ivrs_zero.Finalize();
    auto ivrs_zero_result =
        VerifyAcpiTable(ivrs_zero.Data(), ivrs_zero.Size(), options);
    Check(HasCode(ivrs_zero_result.report, Code::kIvrsZeroLength),
          "IVRS block Length=0 is rejected without looping");

    auto ivrs_entry_overrun = testutil::BuildValidIvrs();
    ivrs_entry_overrun.Put8(68U, 0x48);  // 16-byte entry in a tight block.
    ivrs_entry_overrun.Finalize();
    auto ivrs_entry_result = VerifyAcpiTable(
        ivrs_entry_overrun.Data(), ivrs_entry_overrun.Size(), options);
    Check(HasCode(ivrs_entry_result.report,
                  Code::kIvhdEntryTruncated),
          "Truncated IVHD device entry is rejected");
}

}  // namespace

int main() {
    const MemoryMap map = BuildMemoryMap();
    TestValidTables(map);
    TestDmarAttacks(map);
    TestIvrsAttacks(map);
    TestTpm2Attacks(map);
    TestSdevAttacks(map);
    TestFramingAndChecksum(map);

    std::printf("\n%d checks, %d failures\n", g_checks, g_failures);
    return g_failures == 0 ? 0 : 1;
}
