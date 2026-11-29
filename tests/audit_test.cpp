#include "rviommu/audit.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace {

using rviommu::AuditConfig;
using rviommu::AuditReport;
using rviommu::DevicePolicy;
using rviommu::ErrorCode;
using rviommu::IsolationGroupPolicy;
using rviommu::Region;

int g_failures = 0;

void check(bool condition, const char* expression, int line) {
    if (!condition) {
        ++g_failures;
        std::cerr << "  CHECK FAILED (line " << line << "): " << expression << '\n';
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void dump_report(const AuditReport& report) {
    for (const auto& issue : report.issues) {
        std::cerr << "    issue=" << rviommu::to_string(issue.code)
                  << " dev=" << issue.device_id
                  << " group=" << issue.isolation_group
                  << " addr=0x" << std::hex << issue.address << std::dec
                  << " " << issue.detail << '\n';
    }
}

class TestMemory {
public:
    void map(std::uint64_t base, std::uint64_t size) {
        MemRegion region;
        region.base = base;
        region.bytes.assign(static_cast<std::size_t>(size), 0);
        regions_.push_back(std::move(region));
    }

    std::uint8_t* pointer(std::uint64_t pa, std::size_t length) {
        for (auto& region : regions_) {
            if (pa < region.base) {
                continue;
            }
            const std::uint64_t offset = pa - region.base;
            if (offset <= region.bytes.size() &&
                length <= region.bytes.size() - static_cast<std::size_t>(offset)) {
                return region.bytes.data() + static_cast<std::size_t>(offset);
            }
        }
        return nullptr;
    }

    void store64(std::uint64_t pa, std::uint64_t value) {
        std::uint8_t* p = pointer(pa, sizeof(value));
        if (p == nullptr) {
            std::cerr << "  test fixture write outside mapped memory: 0x" << std::hex << pa
                      << std::dec << '\n';
            ++g_failures;
            return;
        }
        p[0] = static_cast<std::uint8_t>(value >> 0);
        p[1] = static_cast<std::uint8_t>(value >> 8);
        p[2] = static_cast<std::uint8_t>(value >> 16);
        p[3] = static_cast<std::uint8_t>(value >> 24);
        p[4] = static_cast<std::uint8_t>(value >> 32);
        p[5] = static_cast<std::uint8_t>(value >> 40);
        p[6] = static_cast<std::uint8_t>(value >> 48);
        p[7] = static_cast<std::uint8_t>(value >> 56);
    }

    bool read(std::uint64_t pa, void* destination, std::size_t length) const {
        std::uint8_t* out = static_cast<std::uint8_t*>(destination);
        std::size_t done = 0;
        while (done < length) {
            const std::uint64_t current = pa + done;
            bool found = false;
            for (const auto& region : regions_) {
                if (current < region.base) {
                    continue;
                }
                const std::uint64_t offset = current - region.base;
                if (offset >= region.bytes.size()) {
                    continue;
                }
                const std::size_t available =
                    region.bytes.size() - static_cast<std::size_t>(offset);
                const std::size_t chunk = std::min(available, length - done);
                std::memcpy(out + done,
                            region.bytes.data() + static_cast<std::size_t>(offset), chunk);
                done += chunk;
                found = true;
                break;
            }
            if (!found) {
                return false;
            }
        }
        return true;
    }

private:
    struct MemRegion {
        std::uint64_t base = 0;
        std::vector<std::uint8_t> bytes;
    };
    std::vector<MemRegion> regions_;
};

constexpr std::uint64_t kMetaBase = 0x80000000ULL;
constexpr std::uint64_t kMetaSize = 0x01000000ULL;
constexpr std::uint64_t kDdtRoot = 0x80000000ULL;
constexpr std::uint64_t kDdtLeaf = 0x80001000ULL;
constexpr std::uint64_t kPdtRoot1 = 0x80002000ULL;
constexpr std::uint64_t kPdtRoot2 = 0x80004000ULL;
constexpr std::uint64_t kGstageRoot1 = 0x80008000ULL;
constexpr std::uint64_t kGstageRoot2 = 0x8000C000ULL;
constexpr std::uint64_t kGstageL1Dev1 = 0x80010000ULL;
constexpr std::uint64_t kGstageL1Dev2 = 0x80011000ULL;
constexpr std::uint64_t kMsiTable1 = 0x80012000ULL;
constexpr std::uint64_t kMsiTable2 = 0x80014000ULL;
constexpr std::uint64_t kSpaBase1 = 0x100000000ULL;
constexpr std::uint64_t kSpaBase2 = 0x200000000ULL;
constexpr std::uint64_t kImsic1 = 0x100100000ULL;
constexpr std::uint64_t kImsic2 = 0x200100000ULL;
constexpr std::uint64_t kHostProtected = 0x50000000ULL;
constexpr std::uint64_t kHostImsic = 0x70000000ULL;

constexpr std::uint64_t kPage = 4096ULL;
constexpr std::uint64_t k2MiB = 0x200000ULL;
constexpr std::uint64_t kV = 1ULL << 0;
constexpr std::uint64_t kR = 1ULL << 1;
constexpr std::uint64_t kW = 1ULL << 2;
constexpr std::uint64_t kU = 1ULL << 4;
constexpr std::uint64_t kA = 1ULL << 6;
constexpr std::uint64_t kD = 1ULL << 7;

std::uint64_t ppn_field(std::uint64_t pa) {
    return (pa >> 12) << 10;
}

std::uint64_t make_ddtp(std::uint64_t mode, std::uint64_t root) {
    return mode | ((root >> 12) << 10);
}

std::uint64_t make_iohgatp(std::uint64_t mode, std::uint64_t gscid, std::uint64_t root) {
    return (mode << 60) | (gscid << 44) | (root >> 12);
}

std::uint64_t make_pdtp(std::uint64_t mode, std::uint64_t root) {
    return (mode << 60) | ((root >> 12) << 10);
}

std::uint64_t make_msiptp(std::uint64_t mode, std::uint64_t root) {
    return (mode << 60) | (root >> 12);
}

struct Fixture {
    TestMemory memory;
    AuditConfig config;

    Fixture() {
        memory.map(kMetaBase, kMetaSize);
        config.ddtp = make_ddtp(3, kDdtRoot);
        config.extended_dc = true;
        config.host_metadata_regions.push_back(Region{kMetaBase, kMetaSize});
        config.host_protected_regions.push_back(Region{kHostProtected, 0x01000000ULL});
        config.host_imsic_pages.push_back(kHostImsic);

        IsolationGroupPolicy group1;
        group1.id = 10;
        group1.authorized_spa.push_back(Region{kSpaBase1, k2MiB});
        group1.authorized_imsic_pages.push_back(kImsic1);

        IsolationGroupPolicy group2;
        group2.id = 20;
        group2.authorized_spa.push_back(Region{kSpaBase2, k2MiB});
        group2.authorized_imsic_pages.push_back(kImsic2);

        config.isolation_groups.push_back(std::move(group1));
        config.isolation_groups.push_back(std::move(group2));

        DevicePolicy dev1;
        dev1.device_id = 1;
        dev1.isolation_group = 10;
        dev1.whitelisted = true;
        dev1.trusted = true;
        dev1.allow_bare_iohgatp = false;

        DevicePolicy dev2;
        dev2.device_id = 2;
        dev2.isolation_group = 20;
        dev2.whitelisted = true;
        dev2.trusted = false;
        dev2.allow_bare_iohgatp = false;

        config.devices.push_back(dev1);
        config.devices.push_back(dev2);

        build_legal();
    }

    AuditReport run() const {
        return rviommu::audit(config, [this](std::uint64_t pa, void* dst, std::size_t len) {
            return memory.read(pa, dst, len);
        });
    }

    void build_legal() {
        memory.store64(kDdtRoot + 0 * 8, kV | ppn_field(kDdtLeaf));

        write_dc(1, make_iohgatp(8, 0x101, kGstageRoot1),
                 make_pdtp(1, kPdtRoot1), make_msiptp(1, kMsiTable1), 0, 0x100);
        write_dc(2, make_iohgatp(8, 0x202, kGstageRoot2),
                 make_pdtp(1, kPdtRoot2), make_msiptp(1, kMsiTable2), 0, 0x200);

        write_pdt(kPdtRoot1, 0x11);
        write_pdt(kPdtRoot2, 0x22);

        write_gstage_2m(kGstageRoot1, kGstageL1Dev1, kSpaBase1);
        write_gstage_2m(kGstageRoot2, kGstageL1Dev2, kSpaBase2);

        write_msi(kMsiTable1, kImsic1, 3);
        write_msi(kMsiTable2, kImsic2, 3);
    }

    void write_dc(std::uint32_t device_id, std::uint64_t iohgatp, std::uint64_t fsc,
                  std::uint64_t msiptp, std::uint64_t msi_mask, std::uint64_t msi_pattern,
                  std::uint64_t tc_extra = 0) {
        write_dc_at(kDdtLeaf, device_id, iohgatp, fsc, msiptp, msi_mask, msi_pattern,
                    tc_extra);
    }

    void write_dc_at(std::uint64_t table, std::uint32_t device_id, std::uint64_t iohgatp,
                     std::uint64_t fsc, std::uint64_t msiptp, std::uint64_t msi_mask,
                     std::uint64_t msi_pattern, std::uint64_t tc_extra = 0) {
        const std::uint64_t slot = table + (device_id & 0x3FULL) * 64ULL;
        memory.store64(slot + 0, kV | (1ULL << 5) | tc_extra);
        memory.store64(slot + 8, iohgatp);
        memory.store64(slot + 16, 0);
        memory.store64(slot + 24, fsc);
        memory.store64(slot + 32, msiptp);
        memory.store64(slot + 40, msi_mask);
        memory.store64(slot + 48, msi_pattern);
        memory.store64(slot + 56, 0);
    }

    void write_base_dc(std::uint64_t table, std::uint32_t device_id, std::uint64_t iohgatp,
                       std::uint64_t fsc, std::uint64_t tc_extra = 0) {
        const std::uint64_t slot = table + (device_id & 0x7FULL) * 32ULL;
        memory.store64(slot + 0, kV | tc_extra);
        memory.store64(slot + 8, iohgatp);
        memory.store64(slot + 16, 0);
        memory.store64(slot + 24, fsc);
    }

    void write_bare_dc(std::uint32_t device_id) {
        const std::uint64_t slot = kDdtLeaf + (device_id & 0x3FULL) * 64ULL;
        memory.store64(slot + 0, kV);
        memory.store64(slot + 8, 0);
        memory.store64(slot + 16, 0);
        memory.store64(slot + 24, 0);
        memory.store64(slot + 32, 0);
        memory.store64(slot + 40, 0);
        memory.store64(slot + 48, 0);
        memory.store64(slot + 56, 0);
    }

    void write_pdt(std::uint64_t root, std::uint64_t pscid) {
        memory.store64(root + 0, kV | (pscid << 12));
        memory.store64(root + 8, 0);
    }

    void write_pdt3(std::uint64_t root, std::uint64_t mid, std::uint64_t leaf,
                    std::uint64_t pscid) {
        memory.store64(root + 0, kV | ppn_field(mid));
        memory.store64(mid + 0, kV | ppn_field(leaf));
        memory.store64(leaf + 0, kV | (pscid << 12));
        memory.store64(leaf + 8, 0);
    }

    void write_ddt3(std::uint64_t root, std::uint64_t mid, std::uint64_t leaf) {
        memory.store64(root + 0, kV | ppn_field(mid));
        memory.store64(mid + 0, kV | ppn_field(leaf));
    }

    void write_gstage_2m(std::uint64_t root, std::uint64_t l1, std::uint64_t spa) {
        memory.store64(root + 0, kV | ppn_field(l1));
        memory.store64(l1 + 0, kV | kR | kW | kU | kA | kD | ppn_field(spa));
    }

    void write_gstage_1g(std::uint64_t root, std::uint64_t l2, std::uint64_t spa) {
        memory.store64(root + 0, kV | ppn_field(l2));
        memory.store64(l2 + 0, kV | kR | kW | kU | kA | kD | ppn_field(spa));
    }

    void write_gstage_4k(std::uint64_t root, std::uint64_t l1, std::uint64_t l0,
                         std::uint64_t spa) {
        memory.store64(root + 0, kV | ppn_field(l1));
        memory.store64(l1 + 0, kV | ppn_field(l0));
        memory.store64(l0 + 0, kV | kR | kW | kU | kA | kD | ppn_field(spa));
    }

    void write_msi(std::uint64_t table, std::uint64_t target, std::uint64_t mode) {
        memory.store64(table + 0, kV | (mode << 1) | ppn_field(target));
        memory.store64(table + 8, 0);
    }
};

void expect_ok(const AuditReport& report) {
    CHECK(report.ok());
    if (!report.ok()) {
        dump_report(report);
    }
}

void expect_code(const AuditReport& report, ErrorCode code) {
    CHECK(report.has(code));
    if (!report.has(code)) {
        dump_report(report);
    }
}

void test_legal() {
    Fixture f;
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.valid_dcs == 2U);
    CHECK(report.stats.valid_pcs == 2U);
    CHECK(report.stats.gstage_leaves == 2U);
    CHECK(report.stats.msi_ptes == 2U);
    CHECK(report.stats.metadata_pages == 18U);
}

void test_unlisted_bare_bypass() {
    Fixture f;
    f.write_bare_dc(3);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::DeviceNotWhitelisted);
    expect_code(report, ErrorCode::IohgatpBareForbidden);
}

void test_root_misaligned() {
    Fixture f;
    f.write_dc(1, make_iohgatp(8, 0x101, kGstageRoot1 + kPage),
               make_pdtp(1, kPdtRoot1), make_msiptp(1, kMsiTable1), 0, 0x100);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::IohgatpRootMisaligned);
}

void test_illegal_rw() {
    Fixture f;
    f.memory.store64(kGstageL1Dev1 + 0,
                     kV | kW | kU | kA | kD | ppn_field(kSpaBase1));
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::GstageIllegalRw);
}

void test_cross_group_overlap() {
    Fixture f;
    f.memory.store64(kGstageL1Dev2 + 0,
                     kV | kR | kW | kU | kA | kD | ppn_field(kSpaBase1));
    f.config.isolation_groups[1].authorized_spa.push_back(Region{kSpaBase1, k2MiB});
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::DmaCrossGroupOverlap);
}

void test_dma_maps_ddt() {
    Fixture f;
    constexpr std::uint64_t kGstageL0 = 0x80016000ULL;
    f.write_gstage_4k(kGstageRoot1, kGstageL1Dev1, kGstageL0, kDdtLeaf);
    f.config.isolation_groups[0].authorized_spa.push_back(Region{kDdtLeaf, kPage});
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::DmaOverlapsMetadata);
}

void test_msi_other_group() {
    Fixture f;
    f.write_msi(kMsiTable1, kImsic2, 3);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiTargetOtherGroup);
}

void test_msi_host_imsic() {
    Fixture f;
    f.write_msi(kMsiTable1, kHostImsic, 3);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiTargetHostImsic);
}

void test_untrusted_ats() {
    Fixture f;
    f.write_dc(2, make_iohgatp(8, 0x202, kGstageRoot2),
               make_pdtp(1, kPdtRoot2), make_msiptp(1, kMsiTable2), 0, 0x200,
               1ULL << 1);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::AtsForbidden);
}

void test_gscid_conflict() {
    Fixture f;
    f.write_dc(2, make_iohgatp(8, 0x101, kGstageRoot2),
               make_pdtp(1, kPdtRoot2), make_msiptp(1, kMsiTable2), 0, 0x200);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::IohgatpGscidConflict);
}

void test_pdt_aliases_ddt() {
    Fixture f;
    f.write_dc(1, make_iohgatp(8, 0x101, kGstageRoot1),
               make_pdtp(1, kDdtLeaf), make_msiptp(1, kMsiTable1), 0, 0x100);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::PdtPageAlias);
}

void test_ddte_reserved_bits() {
    Fixture f;
    f.memory.store64(kDdtRoot + 0 * 8, kV | (1ULL << 1) | ppn_field(kDdtLeaf));
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::DdteReservedBits);
}

void test_msi_bad_mode() {
    Fixture f;
    f.write_msi(kMsiTable1, kImsic1, 2);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiPteBadMode);
}

void test_msi_reserved_bits() {
    Fixture f;
    f.memory.store64(kMsiTable1, kV | (3ULL << 1) | (1ULL << 3) | ppn_field(kImsic1));
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiPteReservedBits);
}

void test_msi_addr_reserved() {
    Fixture f;
    f.write_dc(1, make_iohgatp(8, 0x101, kGstageRoot1),
               make_pdtp(1, kPdtRoot1), make_msiptp(1, kMsiTable1), 1ULL << 40, 0x100);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiAddrInvalid);
}

void test_ddt_outside_metadata() {
    Fixture f;
    constexpr std::uint64_t kAltRoot = 0x90000000ULL;
    f.memory.map(kAltRoot, kPage);
    f.memory.store64(kAltRoot, kV | ppn_field(kDdtLeaf));
    f.config.ddtp = make_ddtp(3, kAltRoot);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MetadataOutsideProtected);
}

void test_host_protected_overlap() {
    Fixture f;
    f.memory.store64(kGstageL1Dev1 + 0,
                     kV | kR | kW | kU | kA | kD | ppn_field(kHostProtected));
    f.config.isolation_groups[0].authorized_spa.push_back(Region{kHostProtected, k2MiB});
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::DmaOverlapsHostProtected);
}

void test_msi_target_metadata() {
    Fixture f;
    f.config.isolation_groups[0].authorized_imsic_pages.push_back(kMsiTable1);
    f.write_msi(kMsiTable1, kMsiTable1, 3);
    const AuditReport report = f.run();
    expect_code(report, ErrorCode::MsiTargetMetadata);
}

void test_base_dc_one_level_ddt() {
    Fixture f;
    constexpr std::uint64_t kRoot = 0x80020000ULL;
    f.config.extended_dc = false;
    f.config.ddtp = make_ddtp(2, kRoot);
    f.write_base_dc(kRoot, 1, make_iohgatp(8, 0x101, kGstageRoot1), 0);
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.valid_dcs == 1U);
    CHECK(report.stats.msi_ptes == 0U);
}

void test_sv48x4_one_gib_leaf() {
    Fixture f;
    f.write_dc(1, make_iohgatp(9, 0x101, kGstageRoot1),
               make_pdtp(1, kPdtRoot1), make_msiptp(1, kMsiTable1), 0, 0x100);
    f.write_gstage_1g(kGstageRoot1, kGstageL1Dev1, kSpaBase1);
    f.config.isolation_groups[0].authorized_spa.clear();
    f.config.isolation_groups[0].authorized_spa.push_back(Region{kSpaBase1, 1ULL << 30});
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.gstage_leaves == 2U);
}

void test_three_level_ddt() {
    Fixture f;
    constexpr std::uint64_t kRoot = 0x80020000ULL;
    constexpr std::uint64_t kMid = 0x80021000ULL;
    constexpr std::uint64_t kLeaf = 0x80022000ULL;
    f.config.ddtp = make_ddtp(4, kRoot);
    f.write_ddt3(kRoot, kMid, kLeaf);
    f.write_dc_at(kLeaf, 1, make_iohgatp(8, 0x101, kGstageRoot1),
                  make_pdtp(1, kPdtRoot1), make_msiptp(1, kMsiTable1), 0, 0x100);
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.valid_dcs == 1U);
}

void test_three_level_pdt() {
    Fixture f;
    constexpr std::uint64_t kRoot = 0x80020000ULL;
    constexpr std::uint64_t kMid = 0x80021000ULL;
    constexpr std::uint64_t kLeaf = 0x80022000ULL;
    f.write_pdt3(kRoot, kMid, kLeaf, 0x33);
    f.write_dc(1, make_iohgatp(8, 0x101, kGstageRoot1),
               make_pdtp(3, kRoot), make_msiptp(1, kMsiTable1), 0, 0x100);
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.valid_pcs == 2U);
}

void test_msi_mrif_mode() {
    Fixture f;
    f.write_msi(kMsiTable1, kImsic1, 1);
    const AuditReport report = f.run();
    expect_ok(report);
    CHECK(report.stats.msi_ptes == 2U);
}

}  // namespace

int main() {
    struct TestCase {
        const char* name;
        void (*fn)();
    };
    const TestCase tests[] = {
        {"legal_two_group_extended_dc", test_legal},
        {"unlisted_bare_bypass", test_unlisted_bare_bypass},
        {"iohgatp_root_misaligned", test_root_misaligned},
        {"gstage_illegal_rw", test_illegal_rw},
        {"cross_group_2m_overlap", test_cross_group_overlap},
        {"dma_maps_own_ddt", test_dma_maps_ddt},
        {"msi_to_other_group", test_msi_other_group},
        {"msi_to_host_imsic", test_msi_host_imsic},
        {"untrusted_ats", test_untrusted_ats},
        {"gscid_cross_group_conflict", test_gscid_conflict},
        {"pdt_aliases_ddt", test_pdt_aliases_ddt},
        {"ddte_reserved_bits", test_ddte_reserved_bits},
        {"msi_bad_mode", test_msi_bad_mode},
        {"msi_reserved_bits", test_msi_reserved_bits},
        {"msi_addr_reserved_bits", test_msi_addr_reserved},
        {"ddt_outside_metadata", test_ddt_outside_metadata},
        {"host_protected_overlap", test_host_protected_overlap},
        {"msi_target_metadata", test_msi_target_metadata},
        {"base_dc_one_level_ddt", test_base_dc_one_level_ddt},
        {"sv48x4_one_gib_leaf", test_sv48x4_one_gib_leaf},
        {"three_level_ddt", test_three_level_ddt},
        {"three_level_pdt", test_three_level_pdt},
        {"msi_mrif_mode", test_msi_mrif_mode},
    };

    for (const auto& test : tests) {
        const int before = g_failures;
        test.fn();
        if (g_failures == before) {
            std::cout << "[PASS] " << test.name << '\n';
        } else {
            std::cout << "[FAIL] " << test.name << '\n';
        }
    }

    if (g_failures != 0) {
        std::cerr << g_failures << " check(s) failed\n";
        return 1;
    }
    std::cout << "All tests passed\n";
    return 0;
}
