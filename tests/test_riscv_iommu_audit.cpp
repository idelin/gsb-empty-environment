#include "riscv_iommu_audit.hpp"

#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <string>
#include <vector>

namespace {

using namespace riscv_iommu_audit;

constexpr std::uint64_t kDdtRoot = 0x1000U;
constexpr std::uint64_t kDdtLeaf = 0x2000U;
constexpr std::uint64_t kFscRoot = 0x20000U;
constexpr std::uint64_t kFscL2 = 0x21000U;
constexpr std::uint64_t kFscL1 = 0x22000U;
constexpr std::uint64_t kGscRoot = 0x10000U;
constexpr std::uint64_t kGscL2 = 0x40000U;
constexpr std::uint64_t kGscL1 = 0x41000U;
constexpr std::uint64_t kMsiTable = 0x30000U;
constexpr std::uint64_t kDefaultGpa = 0x400000U;
constexpr std::uint64_t kMsiGpa = 0x500000U;
constexpr std::uint64_t kDefaultSpa = 0x600000U;
constexpr std::uint64_t kMsiGstageSpa = 0x700000U;
constexpr std::uint64_t kImsicBase = 0x900000U;

constexpr std::uint64_t bit(unsigned index) {
    return std::uint64_t{1} << index;
}

constexpr std::uint64_t dc_address(std::uint32_t device_id) {
    return kDdtLeaf + ((device_id & 0x3fU) * 64U);
}

constexpr std::uint64_t pte_ppn(std::uint64_t ppn) {
    return ppn << 10U;
}

constexpr std::uint64_t leaf(std::uint64_t ppn, bool user) {
    std::uint64_t value = 1U | bit(1U) | bit(2U) | bit(6U) | bit(7U) |
                          pte_ppn(ppn);
    if (user) {
        value |= bit(4U);
    }
    return value;
}

constexpr std::uint64_t nonleaf(std::uint64_t ppn) {
    return 1U | pte_ppn(ppn);
}

class TestMemory : public MemoryReader {
public:
    explicit TestMemory(std::uint64_t size)
        : bytes_(static_cast<std::size_t>(size), 0) {}

    [[nodiscard]] bool read(std::uint64_t address, void *destination,
                            std::size_t size) const override {
        if (address > bytes_.size() ||
            size > bytes_.size() - static_cast<std::size_t>(address)) {
            return false;
        }
        if (size != 0U) {
            const auto *source =
                bytes_.data() + static_cast<std::size_t>(address);
            auto *target = static_cast<std::uint8_t *>(destination);
            for (std::size_t index = 0U; index < size; ++index) {
                target[index] = source[index];
            }
        }
        return true;
    }

    void write_u64(std::uint64_t address, std::uint64_t value) {
        for (unsigned index = 0U; index < 8U; ++index) {
            bytes_[static_cast<std::size_t>(address) + index] =
                static_cast<std::uint8_t>(value >> (index * 8U));
        }
    }

private:
    std::vector<std::uint8_t> bytes_;
};

void require(bool condition, const std::string &message) {
    if (!condition) {
        std::cerr << "FAIL: " << message << '\n';
        std::exit(1);
    }
}

bool has_error(const AuditReport &report, ErrorCode code) {
    for (const Diagnostic &diagnostic : report.status.diagnostics) {
        if (diagnostic.code == code) {
            return true;
        }
    }
    return false;
}

std::uint64_t dc_word_tc(bool pdtv = false) {
    std::uint64_t value = 1U;
    if (pdtv) {
        value |= bit(5U);
    }
    return value;
}

std::uint64_t iohgatp_sv39x4(std::uint64_t root_ppn, std::uint16_t gscid) {
    return (std::uint64_t{8} << 60U) |
           (static_cast<std::uint64_t>(gscid) << 44U) | root_ppn;
}

std::uint64_t first_stage_sv39(std::uint64_t root_ppn) {
    return (std::uint64_t{8} << 60U) | root_ppn;
}

std::uint64_t msiptp_flat(std::uint64_t root_ppn) {
    return (std::uint64_t{1} << 60U) | root_ppn;
}

void write_dc(TestMemory &memory, std::uint64_t address,
              std::uint64_t tc, std::uint64_t iohgatp,
              std::uint64_t ta, std::uint64_t fsc,
              std::uint64_t msiptp, std::uint64_t mask,
              std::uint64_t pattern) {
    memory.write_u64(address + 0x00U, tc);
    memory.write_u64(address + 0x08U, iohgatp);
    memory.write_u64(address + 0x10U, ta);
    memory.write_u64(address + 0x18U, fsc);
    memory.write_u64(address + 0x20U, msiptp);
    memory.write_u64(address + 0x28U, mask);
    memory.write_u64(address + 0x30U, pattern);
    memory.write_u64(address + 0x38U, 0U);
}

void build_two_level_ddt(TestMemory &memory, std::uint32_t device_id) {
    const std::uint32_t root_index = (device_id >> 6U) & 0x1ffU;
    memory.write_u64(kDdtRoot + static_cast<std::uint64_t>(root_index) * 8U,
                     nonleaf(kDdtLeaf >> 12U));
}

void build_first_stage_4k(TestMemory &memory, std::uint64_t iova,
                          std::uint64_t gpa) {
    const std::uint64_t root_index = (iova >> 30U) & 0x1ffU;
    const std::uint64_t l2_index = (iova >> 21U) & 0x1ffU;
    const std::uint64_t l1_index = (iova >> 12U) & 0x1ffU;
    memory.write_u64(kFscRoot + root_index * 8U, nonleaf(kFscL2 >> 12U));
    memory.write_u64(kFscL2 + l2_index * 8U, nonleaf(kFscL1 >> 12U));
    memory.write_u64(kFscL1 + l1_index * 8U, leaf(gpa >> 12U, true));
}

void build_gstage_4k(TestMemory &memory, std::uint64_t gpa,
                     std::uint64_t spa) {
    const std::uint64_t root_index = (gpa >> 30U) & 0x7ffU;
    const std::uint64_t l2_index = (gpa >> 21U) & 0x1ffU;
    const std::uint64_t l1_index = (gpa >> 12U) & 0x1ffU;
    memory.write_u64(kGscRoot + root_index * 8U, nonleaf(kGscL2 >> 12U));
    memory.write_u64(kGscL2 + l2_index * 8U, nonleaf(kGscL1 >> 12U));
    memory.write_u64(kGscL1 + l1_index * 8U, leaf(spa >> 12U, false));
}

void write_basic_msi_pte(TestMemory &memory, std::uint64_t index,
                         std::uint64_t target_spa) {
    const std::uint64_t value =
        1U | (std::uint64_t{3} << 1U) | pte_ppn(target_spa >> 12U);
    memory.write_u64(kMsiTable + index * 16U, value);
    memory.write_u64(kMsiTable + index * 16U + 8U, 0U);
}

AuditRequest legal_request(TestMemory &memory, std::uint16_t gscid = 0x1234U,
                           std::uint64_t msi_target = kImsicBase) {
    build_two_level_ddt(memory, 1U);
    build_first_stage_4k(memory, 0U, kDefaultGpa);
    build_first_stage_4k(memory, 0x1000U, kMsiGpa);
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    build_gstage_4k(memory, kMsiGpa, kMsiGstageSpa);
    write_basic_msi_pte(memory, 0U, msi_target);

    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, gscid),
             1U | (7U << 12U), first_stage_sv39(kFscRoot >> 12U),
             msiptp_flat(kMsiTable >> 12U), 0U, kMsiGpa >> 12U);

    AuditRequest request;
    request.devices.push_back(DeviceSpec{1U, "vm-a",
                                        (std::uint64_t{3} << 0U) |
                                            (kDdtRoot >> 12U << 10U)});
    request.security_domains.push_back(
        SecurityDomain{"vm-a", {AddressRange{kImsicBase, kPageSize}}, {}});
    request.policy.hypervisor_protected_ranges.push_back(
        AddressRange{0x800000U, 0x100000U});
    request.policy.mmio_ranges.push_back(
        AddressRange{0x900000U, 0x10000U});
    request.policy.authorized_mmio_ranges.push_back(
        AddressRange{0x900000U, 0x10000U});
    return request;
}

void test_legal_two_level_ddt_sv39x4_msi() {
    TestMemory memory(0x100000U);
    AuditRequest request = legal_request(memory);

    AuditReport report = audit(memory, request);
    if (!report.status.ok()) {
        for (const Diagnostic &diagnostic : report.status.diagnostics) {
            std::cerr << error_code_name(diagnostic.code) << ": "
                      << diagnostic.message << " @0x" << std::hex
                      << diagnostic.address << std::dec << '\n';
        }
        for (const PhysicalMapping &mapping :
             report.devices.front().mappings) {
            std::cerr << "mapping in=0x" << std::hex << mapping.input_begin
                      << " out=0x" << mapping.output_begin << std::dec
                      << " size=0x" << std::hex << mapping.size
                      << " msi=" << mapping.msi << std::dec << '\n';
        }
    }
    require(report.status.ok(), "legal 2LVL DDT + Sv39x4 + MSI audit");
    require(report.devices.size() == 1U, "one device result");
    require(report.devices.front().context_valid, "device context valid");
    bool saw_normal = false;
    bool saw_msi = false;
    for (const PhysicalMapping &mapping : report.devices.front().mappings) {
        if (mapping.msi && mapping.output_begin == kImsicBase) {
            saw_msi = true;
        }
        if (!mapping.msi && mapping.output_begin == kDefaultSpa) {
            saw_normal = true;
        }
    }
    require(saw_normal, "normal two-stage mapping is enumerated");
    require(saw_msi, "MSI translation is routed to IMSIC");
}

void test_bare_ddtp_rejected() {
    TestMemory memory(0x100000U);
    AuditRequest request = legal_request(memory);
    request.devices.front().ddtp = 1U;
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::DdtpBare),
            "Bare ddtp must be rejected");
}

void test_gstage_root_misaligned() {
    TestMemory memory(0x100000U);
    AuditRequest request = legal_request(memory, 0x1234U);
    build_two_level_ddt(memory, 1U);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4((kGscRoot >> 12U) | 1U, 0x1234U),
             1U, first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::GStageRootMisaligned),
            "16 KiB-misaligned G-stage root must be rejected");
}

void test_large_page_covers_protected_range() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);

    // First stage: one 2 MiB leaf mapping IOVA [0,2MiB) to GPA [0,2MiB).
    memory.write_u64(kFscRoot, nonleaf(kFscL2 >> 12U));
    memory.write_u64(kFscL2, leaf(0U, true));
    // G-stage: one 2 MiB leaf mapping GPA [0,2MiB) to SPA [8MiB,10MiB).
    memory.write_u64(kGscRoot, nonleaf(kGscL2 >> 12U));
    memory.write_u64(kGscL2, leaf(0x800U, false));

    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x1234U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) | ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    request.policy.hypervisor_protected_ranges.push_back(
        AddressRange{0x900000U, 0x20000U});

    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::ProtectedRangeViolation),
            "superpage crossing a protected range must be rejected");
}

void test_gscid_cross_domain_reuse() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    build_two_level_ddt(memory, 2U);
    for (const std::uint32_t device_id : {1U, 2U}) {
        const std::uint64_t dc = dc_address(device_id);
        write_dc(memory, dc, dc_word_tc(),
                 iohgatp_sv39x4(kGscRoot >> 12U, 0x55U), 1U,
                 first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);
    }

    AuditRequest request;
    const std::uint64_t ddtp =
        (std::uint64_t{3} << 0U) | ((kDdtRoot >> 12U) << 10U);
    request.devices.push_back(DeviceSpec{1U, "vm-a", ddtp});
    request.devices.push_back(DeviceSpec{2U, "vm-b", ddtp});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    request.security_domains.push_back(SecurityDomain{"vm-b", {}, {}});

    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::GscidConflict),
            "same GSCID across security domains must be rejected");
}

void test_reserved_r0w1_pte() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    memory.write_u64(kFscRoot, nonleaf(kFscL2 >> 12U));
    memory.write_u64(kFscL2, nonleaf(kFscL1 >> 12U));
    memory.write_u64(kFscL1,
                     1U | bit(2U) | bit(4U) |
                         pte_ppn(kDefaultGpa >> 12U));
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x1234U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) | ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::PteReservedEncoding),
            "R=0,W=1 leaf encoding must be rejected");
}

void test_msi_pte_to_host_imsic() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    build_first_stage_4k(memory, 0U, kMsiGpa);
    build_gstage_4k(memory, kMsiGpa, kDefaultSpa);
    // Authorized VM IMSIC is 0x900000, but the PTE targets the host file at
    // 0x600000.
    write_basic_msi_pte(memory, 0U, 0x600000U);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x1234U), 1U,
             first_stage_sv39(kFscRoot >> 12U),
             msiptp_flat(kMsiTable >> 12U), 0U, kMsiGpa >> 12U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) | ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(
        SecurityDomain{"vm-a", {AddressRange{kImsicBase, kPageSize}}, {}});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::MsiInterruptFileUnauthorized),
            "MSI PTE targeting another VM/host IMSIC must be rejected");
}

void test_direct_three_level_pdt() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);

    constexpr std::uint64_t pdt_root = 0x50000U;
    constexpr std::uint64_t pdt_mid = 0x51000U;
    constexpr std::uint64_t pdt_leaf = 0x52000U;
    constexpr std::uint32_t pid = 0xabcdeU;
    memory.write_u64(pdt_root + (((pid >> 15U) & 0x1fU) * 8U),
                     nonleaf(pdt_mid >> 12U));
    memory.write_u64(pdt_mid + (((pid >> 6U) & 0x1ffU) * 8U),
                     nonleaf(pdt_leaf >> 12U));
    const std::uint64_t process_context =
        pdt_leaf + ((pid & 0x3fU) * 64U);
    memory.write_u64(process_context + 0U, 1U | (0x44U << 12U));
    memory.write_u64(process_context + 8U, first_stage_sv39(kFscRoot >> 12U));
    for (std::uint64_t offset = 16U; offset < 64U; offset += 8U) {
        memory.write_u64(process_context + offset, 0U);
    }

    build_first_stage_4k(memory, 0U, kDefaultGpa);
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    write_dc(memory, dc_address(1U), dc_word_tc(true),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x1234U), 1U,
             (std::uint64_t{3} << 60U) | (pdt_root >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) | ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    if (!report.status.ok()) {
        for (const Diagnostic &diagnostic : report.status.diagnostics) {
            std::cerr << error_code_name(diagnostic.code) << ": "
                      << diagnostic.message << '\n';
        }
    }
    require(report.status.ok(), "3LVL PDT traversal must be accepted");
    require(report.devices.front().processes.size() == 1U,
            "one process context found");
    require(report.devices.front().processes.front().process_id == pid,
            "process ID reconstructed");
}

void test_three_level_ddt_with_large_device_id() {
    TestMemory memory(0x100000U);
    constexpr std::uint64_t ddt_l2 = 0x60000U;
    constexpr std::uint64_t ddt_l1 = 0x61000U;
    constexpr std::uint32_t device_id = 0x123456U;

    memory.write_u64(kDdtRoot +
                         (((device_id >> 15U) & 0x1ffU) * 8U),
                     nonleaf(ddt_l2 >> 12U));
    memory.write_u64(ddt_l2 +
                         (((device_id >> 6U) & 0x1ffU) * 8U),
                     nonleaf(ddt_l1 >> 12U));
    const std::uint64_t dc =
        ddt_l1 + ((device_id & 0x3fU) * 64U);

    build_first_stage_4k(memory, 0U, kDefaultGpa);
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    write_dc(memory, dc, dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x2222U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{device_id, "vm-a",
                   (std::uint64_t{4} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(report.status.ok(), "3LVL DDT with 24-bit device ID");
    require(report.devices.front().context_valid, "3LVL DDT found DC");
}

void test_sv39_high_canonical_address() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);

    constexpr std::uint64_t high_va = 0xfffffffffffff000U;
    constexpr std::uint64_t gpa = 0x400000U;
    memory.write_u64(kFscRoot + (511U * 8U), nonleaf(kFscL2 >> 12U));
    memory.write_u64(kFscL2 + (511U * 8U), nonleaf(kFscL1 >> 12U));
    memory.write_u64(kFscL1 + (511U * 8U), leaf(gpa >> 12U, true));
    build_gstage_4k(memory, gpa, kDefaultSpa);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x3333U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(report.status.ok(), "high canonical Sv39 mapping must not wrap");
    bool found = false;
    for (const PhysicalMapping &mapping : report.devices.front().mappings) {
        if (mapping.input_begin == high_va &&
            mapping.output_begin == kDefaultSpa) {
            found = true;
        }
    }
    require(found, "high canonical mapping enumerated at correct VA");
}

void test_unauthorized_mmio_mapping() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    build_first_stage_4k(memory, 0U, kDefaultGpa);
    build_gstage_4k(memory, kDefaultGpa, 0xa00000U);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x4444U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    request.policy.mmio_ranges.push_back(
        AddressRange{0xa00000U, 0x200000U});
    request.policy.authorized_mmio_ranges.push_back(
        AddressRange{0xa00000U, 0x800U});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::UnauthorizedMmio),
            "MMIO mapping outside the whitelist must be rejected");
}

void test_msi_mrif_mode() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    build_first_stage_4k(memory, 0U, kMsiGpa);
    build_gstage_4k(memory, kMsiGpa, kDefaultSpa);

    constexpr std::uint64_t mrif = 0xb00000U;
    const std::uint64_t address_field = ((mrif >> 9U) << 7U);
    const std::uint64_t first =
        1U | (std::uint64_t{1} << 1U) | address_field;
    memory.write_u64(kMsiTable, first);
    memory.write_u64(kMsiTable + 8U, 0U);

    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x5555U), 1U,
             first_stage_sv39(kFscRoot >> 12U),
             msiptp_flat(kMsiTable >> 12U), 0U, kMsiGpa >> 12U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(
        SecurityDomain{"vm-a", {}, {AddressRange{mrif, kPageSize}}});
    AuditReport report = audit(memory, request);
    require(report.status.ok(), "MRIF MSI PTE must be accepted");
    bool found = false;
    for (const PhysicalMapping &mapping : report.devices.front().mappings) {
        if (mapping.msi && mapping.output_begin == mrif) {
            found = true;
        }
    }
    require(found, "MRIF target enumerated");
}

void test_device_context_both_stages_bare() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    write_dc(memory, dc_address(1U), dc_word_tc(), 0U, 1U, 0U, 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::BarePassthroughRejected),
            "G-stage Bare + first-stage Bare must be rejected");
}

void test_first_stage_requires_u_bit() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    memory.write_u64(kFscRoot, nonleaf(kFscL2 >> 12U));
    memory.write_u64(kFscL2, nonleaf(kFscL1 >> 12U));
    memory.write_u64(kFscL1, leaf(kDefaultGpa >> 12U, false));
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x6666U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::PteUserPermission),
            "first-stage leaf without U=1 must be rejected");
}

void test_msi_pte_reserved_bit() {
    TestMemory memory(0x100000U);
    build_two_level_ddt(memory, 1U);
    build_first_stage_4k(memory, 0U, kMsiGpa);
    build_gstage_4k(memory, kMsiGpa, kDefaultSpa);
    const std::uint64_t bad =
        1U | (std::uint64_t{3} << 1U) | bit(9U) |
        pte_ppn(kImsicBase >> 12U);
    memory.write_u64(kMsiTable, bad);
    memory.write_u64(kMsiTable + 8U, 0U);
    write_dc(memory, dc_address(1U), dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x7777U), 1U,
             first_stage_sv39(kFscRoot >> 12U),
             msiptp_flat(kMsiTable >> 12U), 0U, kMsiGpa >> 12U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{1U, "vm-a",
                   (std::uint64_t{3} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(
        SecurityDomain{"vm-a", {AddressRange{kImsicBase, kPageSize}}, {}});
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::MsiPteReservedBits),
            "reserved MSI PTE bits must be rejected");
}

void test_single_level_ddt() {
    TestMemory memory(0x100000U);
    constexpr std::uint32_t device_id = 0x2aU;
    const std::uint64_t dc =
        kDdtRoot + (static_cast<std::uint64_t>(device_id) * 64U);
    build_first_stage_4k(memory, 0U, kDefaultGpa);
    build_gstage_4k(memory, kDefaultGpa, kDefaultSpa);
    write_dc(memory, dc, dc_word_tc(),
             iohgatp_sv39x4(kGscRoot >> 12U, 0x8888U), 1U,
             first_stage_sv39(kFscRoot >> 12U), 0U, 0U, 0U);

    AuditRequest request;
    request.devices.push_back(
        DeviceSpec{device_id, "vm-a",
                   (std::uint64_t{2} << 0U) |
                       ((kDdtRoot >> 12U) << 10U)});
    request.security_domains.push_back(SecurityDomain{"vm-a", {}, {}});
    AuditReport report = audit(memory, request);
    require(report.status.ok(), "1LVL DDT must locate an inline DC");
}

void test_wrapping_address_range_rejected() {
    const AddressRange bad{
        std::numeric_limits<std::uint64_t>::max() - 0x1000U, 0x2001U};
    require(!range_is_valid(bad), "wrapping range must be invalid");
    require(!ranges_overlap(bad, AddressRange{0U, 0x1000U}),
            "invalid range must not overlap");

    TestMemory memory(0x100000U);
    AuditRequest request;
    request.policy.hypervisor_protected_ranges.push_back(bad);
    AuditReport report = audit(memory, request);
    require(has_error(report, ErrorCode::InvalidArgument),
            "wrapping policy range must fail closed");
}

void test_msi_address_bit_extraction() {
    DeviceContext context;
    context.msiptp_mode = MsiptpMode::Flat;
    context.msi_addr_mask = 0x30U;
    context.msi_addr_pattern = 0x100U;

    MsiMatch match;
    Status status =
        match_msi_address(context, std::uint64_t{0x120000}, match);
    require(status.ok(), "MSI address match status");
    require(match.matched, "MSI address pattern matches");
    require(match.index == 2U, "interrupt file bits are compacted");

    status = match_msi_address(context, std::uint64_t{0x140000}, match);
    require(status.ok() && !match.matched,
            "fixed MSI address bit mismatch is ignored");
}

} // namespace

int main() {
    test_legal_two_level_ddt_sv39x4_msi();
    test_bare_ddtp_rejected();
    test_gstage_root_misaligned();
    test_large_page_covers_protected_range();
    test_gscid_cross_domain_reuse();
    test_reserved_r0w1_pte();
    test_msi_pte_to_host_imsic();
    test_direct_three_level_pdt();
    test_three_level_ddt_with_large_device_id();
    test_sv39_high_canonical_address();
    test_unauthorized_mmio_mapping();
    test_msi_mrif_mode();
    test_device_context_both_stages_bare();
    test_first_stage_requires_u_bit();
    test_msi_pte_reserved_bit();
    test_single_level_ddt();
    test_wrapping_address_range_rejected();
    test_msi_address_bit_extraction();
    std::cout << "all riscv iommu audit tests passed\n";
    return 0;
}
