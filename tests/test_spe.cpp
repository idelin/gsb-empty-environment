#include "hvsec/spe.h"

#include <cstdint>

#include "test_util.h"

namespace {

using hvsec::Code;
using hvsec::Report;
using hvsec::spe::IpaRange;
using hvsec::spe::MdcrEl2;
using hvsec::spe::PmblimitrEl1;
using hvsec::spe::PmbptrEl1;
using hvsec::spe::PmscrEl1;
using hvsec::spe::Policy;
using hvsec::spe::SwitchEvent;
using hvsec::spe::VmSnapshot;

constexpr std::uint64_t kBufBase = 0x40000000ULL;
constexpr std::uint64_t kBufLimit = 0x40008000ULL;

// MDCR_EL2 raw: TPMS bit 14, E2PB bits [33:32].
std::uint64_t mdcr_raw(bool tpms, std::uint64_t e2pb) {
  return (tpms ? (1ULL << 14) : 0ULL) | (e2pb << 32);
}

VmSnapshot make_guest_spe_vm() {
  VmSnapshot vm;
  vm.vm_id = 7;
  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(false, 3));  // E2PB=0b11 (guest S1+S2)
  vm.pmscr = PmscrEl1::from_raw(0x1ULL | 0x2ULL);   // E0SPE | E1SPE
  vm.limit = PmblimitrEl1::from_raw(kBufLimit | 0x1ULL);  // E=1
  vm.ptr = PmbptrEl1::from_raw(kBufBase);
  vm.writable_ipa_ranges = {IpaRange{kBufBase, kBufBase + 0x10000ULL}};
  return vm;
}

Policy allow_policy() {
  Policy policy;
  policy.allow_guest_spe = true;
  policy.allow_pa_bit = false;
  return policy;
}

Policy deny_policy() {
  Policy policy;
  policy.allow_guest_spe = false;
  policy.allow_pa_bit = false;
  return policy;
}

void test_register_decoding() {
  const MdcrEl2 mdcr = MdcrEl2::from_raw(mdcr_raw(true, 2));
  CHECK(mdcr.tpms);
  CHECK(mdcr.e2pb == hvsec::spe::E2pb::kEl1Stage1);

  const PmscrEl1 pmscr = PmscrEl1::from_raw(0x33ULL);
  CHECK(pmscr.e0spe);
  CHECK(pmscr.e1spe);
  CHECK(pmscr.pa);
  CHECK(pmscr.ts);

  const PmblimitrEl1 limit = PmblimitrEl1::from_raw(0x40001234ULL | 0x1ULL);
  CHECK(limit.e);
  CHECK(limit.limit == 0x40001000ULL);  // LIMIT field is bits [63:12]

  const PmbptrEl1 ptr = PmbptrEl1::from_raw(0xDEADBEEFULL);
  CHECK(ptr.ptr == 0xDEADBEEFULL);
}

void test_legal_guest_spe_isolation() {
  const Policy policy = allow_policy();
  const VmSnapshot vm = make_guest_spe_vm();
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(report.ok());
  CHECK(report.findings().empty());
}

void test_deny_policy_requires_tpms_and_el2_owned() {
  const Policy policy = deny_policy();
  VmSnapshot vm = make_guest_spe_vm();
  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(true, 0));  // TPMS=1, E2PB=0b00
  vm.limit = PmblimitrEl1::from_raw(0);            // buffer disabled
  Report good;
  hvsec::spe::validate_vm(policy, vm, good);
  CHECK(good.ok());

  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(false, 0));  // TPMS=0
  Report bad_trap;
  hvsec::spe::validate_vm(policy, vm, bad_trap);
  CHECK(!bad_trap.ok());
  CHECK_HAS_CODE(bad_trap, Code::kSpeTrapMissing);

  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(true, 3));  // E2PB != 0b00
  Report bad_e2pb;
  hvsec::spe::validate_vm(policy, vm, bad_e2pb);
  CHECK(!bad_e2pb.ok());
  CHECK_HAS_CODE(bad_e2pb, Code::kSpeE2pbNotEl2WhenDenied);
}

void test_e2pb_host_owned_rejected() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(false, 0));  // E2PB=0b00: EL2 space
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kSpeE2pbHostOwned);
}

void test_e2pb_reserved_rejected() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  vm.mdcr = MdcrEl2::from_raw(mdcr_raw(false, 1));  // E2PB=0b01: reserved
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kSpeE2pbReserved);
}

void test_buffer_ptr_out_of_bounds() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  vm.ptr = PmbptrEl1::from_raw(kBufLimit);  // PTR == LIMIT
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kSpeBufferPtrOutOfBounds);
}

void test_buffer_outside_authorized_range() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  // Buffer extends past the authorized writable IPA range.
  vm.limit = PmblimitrEl1::from_raw((kBufBase + 0x20000ULL) | 0x1ULL);
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kSpeBufferOutsideAuthorizedRange);
}

void test_buffer_spanning_multiple_ranges_ok() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  // Buffer covered by two adjacent authorized ranges.
  vm.writable_ipa_ranges = {IpaRange{kBufBase, kBufBase + 0x4000ULL},
                            IpaRange{kBufBase + 0x4000ULL, kBufLimit}};
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(report.ok());
}

void test_pa_bit_leak_rejected() {
  const Policy policy = allow_policy();
  VmSnapshot vm = make_guest_spe_vm();
  vm.pmscr = PmscrEl1::from_raw(0x1ULL | (1ULL << 4));  // PA=1
  Report report;
  hvsec::spe::validate_vm(policy, vm, report);
  CHECK(!report.ok());
  CHECK_HAS_CODE(report, Code::kSpePhysicalAddressLeak);
}

void test_switch_out_leak() {
  SwitchEvent event;
  event.vm_id = 7;
  event.psb_csync_done = true;
  event.limit_at_switchout = PmblimitrEl1::from_raw(0);  // E=0
  Report good;
  hvsec::spe::validate_switch_out(event, good);
  CHECK(good.ok());

  // Buffer left enabled across the VM switch.
  event.limit_at_switchout = PmblimitrEl1::from_raw(kBufLimit | 0x1ULL);
  Report enabled;
  hvsec::spe::validate_switch_out(event, enabled);
  CHECK(!enabled.ok());
  CHECK_HAS_CODE(enabled, Code::kSpeBufferEnabledOnSwitchOut);

  // PSB CSYNC not executed before switch-out.
  event.psb_csync_done = false;
  event.limit_at_switchout = PmblimitrEl1::from_raw(0);
  Report no_drain;
  hvsec::spe::validate_switch_out(event, no_drain);
  CHECK(!no_drain.ok());
  CHECK_HAS_CODE(no_drain, Code::kSpePsbCsyncMissing);
}

}  // namespace

void run_spe_tests() {
  test_register_decoding();
  test_legal_guest_spe_isolation();
  test_deny_policy_requires_tpms_and_el2_owned();
  test_e2pb_host_owned_rejected();
  test_e2pb_reserved_rejected();
  test_buffer_ptr_out_of_bounds();
  test_buffer_outside_authorized_range();
  test_buffer_spanning_multiple_ranges_ok();
  test_pa_bit_leak_rejected();
  test_switch_out_leak();
}
