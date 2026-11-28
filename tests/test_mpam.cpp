#include "hvsec/mpam.h"

#include <cstdint>
#include <vector>

#include "test_util.h"

namespace {

using hvsec::Code;
using hvsec::Report;
using hvsec::mpam::HostInfo;
using hvsec::mpam::Mpam1El1;
using hvsec::mpam::MpamIdrEl1;
using hvsec::mpam::MpamhcrEl2;
using hvsec::mpam::Policy;
using hvsec::mpam::VmSnapshot;
using hvsec::mpam::VpmSnapshot;

// MPAMIDR_EL1 raw value: PARTID_MAX=15, PMG_MAX=1, HAS_HCR=1.
constexpr std::uint64_t kHostIdrRaw = 15ULL | (1ULL << 16) | (1ULL << 32);

HostInfo make_host() {
  HostInfo host;
  host.idr = MpamIdrEl1::from_raw(kHostIdrRaw);
  host.reserved_partid = 0;
  return host;
}

// MPAMHCR_EL2 raw value with EL0_VPMEN, EL1_VPMEN and TRAP_MPAMIDR_EL1 set.
constexpr std::uint64_t kHcrGoodRaw = 0x1ULL | 0x2ULL | (1ULL << 8);

VmSnapshot make_vm(std::uint32_t vm_id, std::uint32_t tenant_id,
                   std::uint32_t vpmv, std::uint64_t vpm0,
                   std::uint16_t partid_i, std::uint16_t partid_d) {
  VmSnapshot vm;
  vm.vm_id = vm_id;
  vm.tenant_id = tenant_id;
  vm.hcr = MpamhcrEl2::from_raw(kHcrGoodRaw);
  vm.vpm.vpmv = vpmv;
  vm.vpm.vpm[0] = vpm0;
  vm.mpam1 = Mpam1El1::from_raw(static_cast<std::uint64_t>(partid_i) |
                                (static_cast<std::uint64_t>(partid_d) << 16));
  return vm;
}

std::uint64_t pack_slots(std::uint16_t s0, std::uint16_t s1, std::uint16_t s2,
                         std::uint16_t s3) {
  return static_cast<std::uint64_t>(s0) |
         (static_cast<std::uint64_t>(s1) << 16) |
         (static_cast<std::uint64_t>(s2) << 32) |
         (static_cast<std::uint64_t>(s3) << 48);
}

void test_register_decoding() {
  const MpamIdrEl1 idr = MpamIdrEl1::from_raw(kHostIdrRaw);
  CHECK(idr.partid_max == 15);
  CHECK(idr.pmg_max == 1);
  CHECK(idr.has_hcr);

  const MpamhcrEl2 hcr = MpamhcrEl2::from_raw(kHcrGoodRaw);
  CHECK(hcr.el0_vpmen);
  CHECK(hcr.el1_vpmen);
  CHECK(hcr.trap_mpamidr_el1);

  const Mpam1El1 mpam1 = Mpam1El1::from_raw(
      0x0003ULL | (0x0007ULL << 16) | (0x1ULL << 32) | (0x1ULL << 40));
  CHECK(mpam1.partid_i == 3);
  CHECK(mpam1.partid_d == 7);
  CHECK(mpam1.pmg_i == 1);
  CHECK(mpam1.pmg_d == 1);

  VpmSnapshot vpm;
  vpm.vpmv = 0x5;  // slots 0 and 2 valid
  vpm.vpm[0] = pack_slots(11, 12, 13, 14);
  CHECK(vpm.slot_valid(0));
  CHECK(!vpm.slot_valid(1));
  CHECK(vpm.slot_valid(2));
  CHECK(!vpm.slot_valid(32));
  CHECK(vpm.slot_phy_partid(0) == 11);
  CHECK(vpm.slot_phy_partid(2) == 13);
}

void test_legal_multi_tenant_isolation() {
  const HostInfo host = make_host();
  const Policy policy;
  // Tenant 1 owns PhyPARTIDs {5, 6}; tenant 2 owns PhyPARTID {9}.
  const VmSnapshot vm1 = make_vm(1, 100, 0x3, pack_slots(5, 6, 0, 0), 0, 1);
  const VmSnapshot vm2 = make_vm(2, 200, 0x1, pack_slots(9, 0, 0, 0), 0, 0);
  Report report;
  hvsec::mpam::validate_isolation(host, policy, {vm1, vm2}, report);
  CHECK(report.ok());
  CHECK(report.findings().empty());
}

void test_cross_tenant_phy_partid_sharing() {
  const HostInfo host = make_host();
  const Policy policy;
  // Both tenants map PhyPARTID 5: shared LLC partition side channel.
  const VmSnapshot vm1 = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  const VmSnapshot vm2 = make_vm(2, 200, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  Report report;
  hvsec::mpam::validate_isolation(host, policy, {vm1, vm2}, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamCrossTenantSharing);
}

void test_same_tenant_sharing_allowed() {
  const HostInfo host = make_host();
  const Policy policy;
  // Two VMs of the same tenant may share a PhyPARTID.
  const VmSnapshot vm1 = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  const VmSnapshot vm2 = make_vm(2, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  Report report;
  hvsec::mpam::validate_isolation(host, policy, {vm1, vm2}, report);
  CHECK(report.ok());
}

void test_el1_vpmen_disabled_passthrough() {
  const HostInfo host = make_host();
  const Policy policy;
  VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  // EL1_VPMEN=0: guest EL1 would use physical PARTIDs directly.
  vm.hcr = MpamhcrEl2::from_raw(0x1ULL | (1ULL << 8));
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamEl1VpmenDisabled);
  CHECK(!testutil::has_code(report, Code::kMpamEl0VpmenDisabled));
}

void test_el0_vpmen_disabled_passthrough() {
  const HostInfo host = make_host();
  const Policy policy;
  VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  vm.hcr = MpamhcrEl2::from_raw(0x2ULL | (1ULL << 8));
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamEl0VpmenDisabled);
}

void test_mpamidr_trap_missing() {
  const HostInfo host = make_host();
  const Policy policy;
  VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  vm.hcr = MpamhcrEl2::from_raw(0x1ULL | 0x2ULL);  // no TRAP_MPAMIDR_EL1
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamIdrTrapMissing);
}

void test_phy_partid_out_of_range() {
  const HostInfo host = make_host();
  const Policy policy;
  // PARTID_MAX is 15; PhyPARTID 16 is out of range.
  const VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(16, 0, 0, 0), 0, 0);
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamPhyPartidOutOfRange);
}

void test_phy_partid_reserved_zero() {
  const HostInfo host = make_host();
  const Policy policy;
  // Slot 1 maps to host-reserved PARTID 0.
  const VmSnapshot vm = make_vm(1, 100, 0x3, pack_slots(5, 0, 0, 0), 0, 0);
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamPhyPartidReserved);
}

void test_guest_partid_unmapped() {
  const HostInfo host = make_host();
  const Policy policy;
  // Bitmap only validates slot 0, but PARTID_D references slot 3.
  const VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 3);
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamGuestPartidUnmapped);
}

void test_pmg_out_of_range() {
  const HostInfo host = make_host();
  const Policy policy;
  VmSnapshot vm = make_vm(1, 100, 0x1, pack_slots(5, 0, 0, 0), 0, 0);
  // PMG_MAX is 1; PMG_I = 2.
  vm.mpam1 = Mpam1El1::from_raw(0x0ULL | (2ULL << 32));
  Report report;
  hvsec::mpam::validate_vm(host, policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kMpamPmgOutOfRange);
}

}  // namespace

void run_mpam_tests() {
  test_register_decoding();
  test_legal_multi_tenant_isolation();
  test_cross_tenant_phy_partid_sharing();
  test_same_tenant_sharing_allowed();
  test_el1_vpmen_disabled_passthrough();
  test_el0_vpmen_disabled_passthrough();
  test_mpamidr_trap_missing();
  test_phy_partid_out_of_range();
  test_phy_partid_reserved_zero();
  test_guest_partid_unmapped();
  test_pmg_out_of_range();
}
