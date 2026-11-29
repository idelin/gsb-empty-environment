#include "mpk_audit/mpk_audit.hpp"
#include "test_framework.hpp"

using namespace mpk_audit;

namespace {

bool hasFinding(const std::vector<Finding>& findings, FindingType type) {
  for (const Finding& finding : findings) {
    if (finding.type == type) {
      return true;
    }
  }
  return false;
}

const Finding* findOf(const std::vector<Finding>& findings,
                      FindingType type) {
  for (const Finding& finding : findings) {
    if (finding.type == type) {
      return &finding;
    }
  }
  return nullptr;
}

} // namespace

TEST_CASE(wxor_violation_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 va = 0x00000000A00000ULL;
  builder.map4k(va, makePteFlags(true, true, true, false, 2, false));

  AuditPolicy policy;
  policy.sandbox_pkeys = {2};
  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  auditor.auditLeafConfig(
      translate(memory, WalkConfig{false, builder.cr3()}, va));

  const Finding* f = findOf(auditor.findings(), FindingType::kWxorViolation);
  CHECK(f != nullptr);
  CHECK_EQ(f->severity, FindingSeverity::kError);
}

TEST_CASE(clean_nx_data_and_rx_code_pass_config) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 code_va = 0x00000000B00000ULL;
  const u64 data_va = 0x00000000B01000ULL;
  builder.map4k(code_va, makePteFlags(true, false, true, false, 2, false));
  builder.map4k(data_va, makePteFlags(true, true, true, false, 2, true));

  AuditPolicy policy;
  policy.sandbox_pkeys = {2};
  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  auditor.auditLeafConfig(
      translate(memory, WalkConfig{false, builder.cr3()}, code_va));
  auditor.auditLeafConfig(
      translate(memory, WalkConfig{false, builder.cr3()}, data_va));
  CHECK_EQ(auditor.findings().size(), 0U);
}

TEST_CASE(key_page_on_default_pkey_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 key_va = 0x00000000C00000ULL;
  builder.map4k(key_va, makePteFlags(true, false, true, false, 0, true));

  AuditPolicy policy;
  policy.key_pkey = 7;
  policy.key_ranges = {AddressRange{key_va, key_va + kPageSize}};
  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  auditor.auditLeafConfig(
      translate(memory, WalkConfig{false, builder.cr3()}, key_va));

  CHECK(hasFinding(auditor.findings(),
                   FindingType::kKeyPageDefaultPkey));

  // The same page on the dedicated key domain is acceptable.
  SparsePhysicalMemory memory2;
  PageTableBuilder builder2(memory2, false);
  builder2.map4k(key_va, makePteFlags(true, false, true, false, 7, true));
  Auditor auditor2(policy, memory2, WalkConfig{false, builder2.cr3()});
  auditor2.auditLeafConfig(
      translate(memory2, WalkConfig{false, builder2.cr3()}, key_va));
  CHECK(!hasFinding(auditor2.findings(),
                    FindingType::kKeyPageDefaultPkey));
}

TEST_CASE(kernel_page_pkey_misuse_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 kernel_va = 0xFFFF800020000000ULL;
  builder.map4k(kernel_va,
                makePteFlags(true, true, false, false, 9, false));

  AuditPolicy policy;
  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  auditor.auditLeafConfig(
      translate(memory, WalkConfig{false, builder.cr3()}, kernel_va));
  CHECK(hasFinding(auditor.findings(),
                   FindingType::kKernelPkeyMisuse));
}

TEST_CASE(illegal_wrpkru_in_sandbox_code_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 code_va = 0x00000000D00000ULL;
  builder.map4k(code_va, makePteFlags(true, false, true, false, 2, false));
  const Translation t =
      translate(memory, WalkConfig{false, builder.cr3()}, code_va);
  memory.writeByte(t.physical_address, 0x0F);
  memory.writeByte(t.physical_address + 1U, 0x01);
  memory.writeByte(t.physical_address + 2U, 0xEF);

  AuditPolicy policy;
  policy.sandbox_pkeys = {2};
  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  SparseVirtualByteSource source(memory, memory,
                                 WalkConfig{false, builder.cr3()});
  auditor.auditLeafCode(t, source);

  const Finding* f =
      findOf(auditor.findings(), FindingType::kIllegalPkeyWrite);
  CHECK(f != nullptr);
  CHECK_EQ(f->address, code_va);
}

TEST_CASE(gated_wrpkru_allowed_but_xrstor_outside_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 code_va = 0x00000000E00000ULL;
  const u64 gate_va = code_va + 0x100ULL;
  builder.map4k(code_va, makePteFlags(true, false, true, false, 2, false));
  const Translation t =
      translate(memory, WalkConfig{false, builder.cr3()}, code_va);

  // WRPKRU inside the gate window is whitelisted.
  memory.writeByte(t.physical_address + 0x100ULL, 0x0F);
  memory.writeByte(t.physical_address + 0x101ULL, 0x01);
  memory.writeByte(t.physical_address + 0x102ULL, 0xEF);
  // XRSTOR elsewhere in the same executable page is not.
  memory.writeByte(t.physical_address + 0x200ULL, 0x0F);
  memory.writeByte(t.physical_address + 0x201ULL, 0xAE);
  memory.writeByte(t.physical_address + 0x202ULL, 0x28);

  AuditPolicy policy;
  policy.sandbox_pkeys = {2};
  SwitchGate gate;
  gate.range = AddressRange{gate_va, gate_va + 16ULL};
  gate.expected_exit_pkru = Pkru::allowAll();
  policy.gates = {gate};

  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  SparseVirtualByteSource source(memory, memory,
                                 WalkConfig{false, builder.cr3()});
  auditor.auditLeafCode(t, source);

  bool saw_xrstor = false;
  for (const Finding& f : auditor.findings()) {
    if (f.type == FindingType::kIllegalPkeyWrite) {
      saw_xrstor = true;
      CHECK_EQ(f.address, code_va + 0x200ULL);
    }
  }
  CHECK(saw_xrstor);
}

TEST_CASE(gate_exit_pkru_leak_flagged) {
  AuditPolicy policy;
  policy.trusted_pkeys = {1};
  policy.key_pkey = 7;
  SwitchGate gate;
  gate.range = AddressRange{0x10000ULL, 0x10100ULL};
  gate.expected_exit_pkru = Pkru::allowAll();
  policy.gates = {gate};

  SparsePhysicalMemory memory;
  Auditor auditor(policy, memory, WalkConfig{false, 0});

  // Exit leaves trusted domain 1 fully open (AD=0 WD=0): a leak.
  auditor.checkGateRestoration(gate, Pkru::allowAll());
  CHECK(hasFinding(auditor.findings(),
                   FindingType::kGateNotRestored));

  // Restoring a state that denies the privileged domain is clean.
  Auditor auditor2(policy, memory, WalkConfig{false, 0});
  Pkru restored;
  restored.setAccessDisabled(1, true);
  restored.setAccessDisabled(7, true);
  auditor2.checkGateRestoration(gate, restored);
  CHECK(!hasFinding(auditor2.findings(),
                    FindingType::kGateNotRestored));
}

TEST_CASE(unpaired_gate_switch_flagged) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);
  const u64 gate_va = 0x00000000F00000ULL;
  builder.map4k(gate_va, makePteFlags(true, false, true, false, 2, false));
  const Translation t =
      translate(memory, WalkConfig{false, builder.cr3()}, gate_va);
  // Single WRPKRU with no matching restore.
  memory.writeByte(t.physical_address, 0x0F);
  memory.writeByte(t.physical_address + 1U, 0x01);
  memory.writeByte(t.physical_address + 2U, 0xEF);

  AuditPolicy policy;
  SwitchGate gate;
  gate.range = AddressRange{gate_va, gate_va + kPageSize};
  gate.check_exit = false;
  policy.gates = {gate};

  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  SparseVirtualByteSource source(memory, memory,
                                 WalkConfig{false, builder.cr3()});
  auditor.auditGate(gate, source, nullptr);
  CHECK(hasFinding(auditor.findings(),
                   FindingType::kGateUnpairedSwitch));
}

TEST_CASE(full_audit_end_to_end) {
  SparsePhysicalMemory memory;
  PageTableBuilder builder(memory, false);

  const u64 code_va = 0x00000010000000ULL;
  const u64 key_va = 0x00000010001000ULL;
  const u64 bad_code_va = 0x00000010002000ULL;

  // RX sandbox code page.
  builder.map4k(code_va, makePteFlags(true, false, true, false, 2, false));
  // Key page correctly placed on the dedicated key domain.
  builder.map4k(key_va, makePteFlags(true, false, true, false, 7, true));
  // W^X-violating page that also embeds a WRPKRU.
  builder.map4k(bad_code_va,
                makePteFlags(true, true, true, false, 2, false));
  const Translation bad =
      translate(memory, WalkConfig{false, builder.cr3()}, bad_code_va);
  memory.writeByte(bad.physical_address + 0x40ULL, 0x0F);
  memory.writeByte(bad.physical_address + 0x41ULL, 0x01);
  memory.writeByte(bad.physical_address + 0x42ULL, 0xEF);

  AuditPolicy policy;
  policy.sandbox_pkeys = {2};
  policy.trusted_pkeys = {1};
  policy.key_pkey = 7;
  policy.key_ranges = {AddressRange{key_va, key_va + kPageSize}};

  Auditor auditor(policy, memory, WalkConfig{false, builder.cr3()});
  const auto findings = auditor.runFullAudit(
      {code_va, key_va, bad_code_va}, memory);

  CHECK(hasFinding(findings, FindingType::kWxorViolation));
  CHECK(hasFinding(findings, FindingType::kIllegalPkeyWrite));
  CHECK(!hasFinding(findings, FindingType::kKeyPageDefaultPkey));
  CHECK(!hasFinding(findings, FindingType::kKernelPkeyMisuse));
}
