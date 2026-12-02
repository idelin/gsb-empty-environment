#include "armv8m_sau.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

namespace {

using armv8m::Attribution;
using armv8m::BufferAccess;
using armv8m::BufferCheckError;
using armv8m::DiagnosticCode;
using armv8m::IdauConfig;
using armv8m::IdauRegion;
using armv8m::IdauState;
using armv8m::InstructionImage;
using armv8m::MpuConfig;
using armv8m::MpuPermissions;
using armv8m::MpuRegion;
using armv8m::Privilege;
using armv8m::RawSauRegion;
using armv8m::SauConfig;
using armv8m::SauRegion;
using armv8m::SecurityModel;
using armv8m::SecurityState;
using armv8m::TtVariant;

int g_failures = 0;

void expect(bool condition, const std::string& expression, int line) {
  if (!condition) {
    std::cerr << "FAIL line " << line << ": " << expression << '\n';
    ++g_failures;
  }
}

#define EXPECT(expression) expect((expression), #expression, __LINE__)

bool has_diagnostic(const armv8m::SauParseResult& result,
                    DiagnosticCode code) {
  return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                     [&](const armv8m::Diagnostic& diagnostic) {
                       return diagnostic.code == code;
                     });
}

bool has_finding(const armv8m::NscAuditResult& result,
                 DiagnosticCode code) {
  return std::any_of(result.findings.begin(), result.findings.end(),
                     [&](const armv8m::Diagnostic& finding) {
                       return finding.code == code;
                     });
}

RawSauRegion raw_region(std::uint32_t index, std::uint32_t base,
                        std::uint32_t limit, bool nsc = false) {
  RawSauRegion region;
  region.index = index;
  region.rbar = armv8m::sau_rbar_word(base);
  region.rlar = armv8m::sau_rlar_word(limit, nsc, true);
  return region;
}

SauConfig sau_with_region(std::uint32_t base, std::uint32_t limit, bool nsc,
                          bool all_ns = true) {
  SauConfig config;
  config.enabled = true;
  config.all_ns = all_ns;
  config.sregion = 8;
  config.regions.push_back(
      SauRegion{0, base, limit, nsc});
  return config;
}

MpuRegion rw_region(std::uint32_t base, std::uint32_t limit, bool secure,
                    std::uint8_t number, bool writable = true) {
  MpuRegion region;
  region.base = base;
  region.limit = limit;
  region.secure = secure;
  region.number = number;
  region.privileged = MpuPermissions{true, writable, true};
  region.unprivileged = MpuPermissions{true, writable, true};
  return region;
}

void test_little_endian_parse_and_validation() {
  std::array<std::uint8_t, 4> ctrl{};
  std::array<std::uint8_t, 4> type{};
  std::array<std::uint8_t, 16> regions{};
  armv8m::store_le32(ctrl.data(),
                     armv8m::sau_ctrl_word(true, false));
  armv8m::store_le32(type.data(), armv8m::sau_type_word(2));
  armv8m::store_le32(regions.data(),
                     armv8m::sau_rbar_word(0x00001000u));
  armv8m::store_le32(regions.data() + 4,
                     armv8m::sau_rlar_word(0x0000103Fu, true, true));
  armv8m::store_le32(regions.data() + 8,
                     armv8m::sau_rbar_word(0x00002000u));
  armv8m::store_le32(regions.data() + 12,
                     armv8m::sau_rlar_word(0x0000203Fu, false, true));

  const auto parsed = armv8m::parse_sau_registers_le(
      ctrl.data(), type.data(), regions.data());
  EXPECT(parsed.accepted);
  EXPECT(parsed.config.enabled);
  EXPECT(!parsed.config.all_ns);
  EXPECT(parsed.config.sregion == 2);
  EXPECT(parsed.config.regions.size() == 2);
  EXPECT(parsed.config.regions[0].base == 0x1000u);
  EXPECT(parsed.config.regions[0].limit == 0x103Fu);
  EXPECT(parsed.config.regions[0].nsc);
  EXPECT(parsed.config.regions[1].base == 0x2000u);
  EXPECT(parsed.config.regions[1].limit == 0x203Fu);

  auto bad_ctrl = armv8m::parse_sau_registers(0x4u, 0x0u, {});
  EXPECT(!bad_ctrl.accepted);
  EXPECT(has_diagnostic(bad_ctrl, DiagnosticCode::SauCtrlReservedBits));

  auto bad_type = armv8m::parse_sau_registers(0x1u, 0x100u, {});
  EXPECT(!bad_type.accepted);
  EXPECT(has_diagnostic(bad_type, DiagnosticCode::SauTypeReservedBits));

  auto bad_rbar = raw_region(0, 0x1000, 0x101F);
  bad_rbar.rbar |= 0x1u;
  auto parsed_bad_rbar =
      armv8m::parse_sau_registers(0x1u, 0x1u, {bad_rbar});
  EXPECT(!parsed_bad_rbar.accepted);
  EXPECT(has_diagnostic(parsed_bad_rbar,
                        DiagnosticCode::SauRbarReservedBits));

  auto bad_rlar = raw_region(0, 0x1000, 0x101F);
  bad_rlar.rlar |= 0x4u;
  auto parsed_bad_rlar =
      armv8m::parse_sau_registers(0x1u, 0x1u, {bad_rlar});
  EXPECT(!parsed_bad_rlar.accepted);
  EXPECT(has_diagnostic(parsed_bad_rlar,
                        DiagnosticCode::SauRlarReservedBits));

  const auto inverted = armv8m::parse_sau_registers(
      0x1u, 0x1u, {raw_region(0, 0x2000, 0x1000)});
  EXPECT(!inverted.accepted);
  EXPECT(has_diagnostic(inverted,
                        DiagnosticCode::SauRegionLimitBeforeBase));

  const auto out_of_range = armv8m::parse_sau_registers(
      0x1u, 0x1u, {raw_region(8, 0x1000, 0x101F)});
  EXPECT(!out_of_range.accepted);
  EXPECT(has_diagnostic(out_of_range,
                        DiagnosticCode::SauRegionIndexOutOfRange));

  const auto duplicate = armv8m::parse_sau_registers(
      0x1u, 0x2u,
      {raw_region(0, 0x1000, 0x101F),
       raw_region(0, 0x1020, 0x103F)});
  EXPECT(!duplicate.accepted);
  EXPECT(has_diagnostic(duplicate,
                        DiagnosticCode::DuplicateSauRegionIndex));
}

void test_enable_allns_combinations() {
  IdauConfig idau;
  idau.default_state = IdauState::NS;

  SauConfig disabled_secure;
  disabled_secure.enabled = false;
  disabled_secure.all_ns = false;
  EXPECT(SecurityModel(disabled_secure, idau).security_at(0x1000) ==
         SecurityState::S);

  SauConfig disabled_ns;
  disabled_ns.enabled = false;
  disabled_ns.all_ns = true;
  EXPECT(SecurityModel(disabled_ns, idau).security_at(0x1000) ==
         SecurityState::NS);

  SauConfig enabled_secure;
  enabled_secure.enabled = true;
  enabled_secure.all_ns = false;
  EXPECT(SecurityModel(enabled_secure, idau).security_at(0x1000) ==
         SecurityState::S);

  SauConfig enabled_ns;
  enabled_ns.enabled = true;
  enabled_ns.all_ns = true;
  EXPECT(SecurityModel(enabled_ns, idau).security_at(0x1000) ==
         SecurityState::NS);

  SauConfig explicit_region = sau_with_region(0x2000, 0x201F, false,
                                               true);
  EXPECT(SecurityModel(explicit_region, idau).security_at(0x2000) ==
         SecurityState::S);
  EXPECT(SecurityModel(explicit_region, idau).security_at(0x2020) ==
         SecurityState::NS);
}

void test_overlap_detection_and_degradation() {
  const auto parsed = armv8m::parse_sau_registers(
      0x3u, 0x2u,
      {raw_region(0, 0x1000, 0x103F, false),
       raw_region(1, 0x1020, 0x105F, true)});
  EXPECT(parsed.accepted);
  EXPECT(parsed.has_overlap());
  EXPECT(has_diagnostic(parsed, DiagnosticCode::OverlappingSauRegions));

  IdauConfig idau;
  idau.default_state = IdauState::NS;
  SecurityModel model(parsed.config, idau);

  const Attribution overlap = model.attribute(0x1020);
  EXPECT(overlap.state == SecurityState::S);
  EXPECT(overlap.sau_region_valid);
  EXPECT(overlap.sau_region == 0);

  const Attribution after_overlap = model.attribute(0x1040);
  EXPECT(after_overlap.state == SecurityState::NSC);
  EXPECT(after_overlap.sau_region == 1);
  EXPECT(model.security_at(0x2000) == SecurityState::NS);
}

void test_sau_idau_merge() {
  IdauConfig idau;
  idau.default_state = IdauState::NS;
  idau.regions.push_back(IdauRegion{0x3000, 0x301F, IdauState::NSC, 7});
  idau.regions.push_back(IdauRegion{0x3020, 0x303F, IdauState::S, 8});
  idau.regions.push_back(
      IdauRegion{0x3040, 0x305F, IdauState::Exempt, 9});

  SauConfig sau;
  sau.enabled = true;
  sau.all_ns = true;
  sau.regions.push_back(SauRegion{0, 0x3010, 0x305F, true});

  SecurityModel model(sau, idau);
  const Attribution promoted = model.attribute(0x3020);
  EXPECT(promoted.state == SecurityState::S);
  EXPECT(promoted.idau_region == 8);
  EXPECT(promoted.idau_region_valid);
  EXPECT(promoted.sau_region == 0);
  EXPECT(promoted.sau_region_valid);

  const Attribution nsc = model.attribute(0x3000);
  EXPECT(nsc.state == SecurityState::NSC);
  EXPECT(nsc.idau_region == 7);
  EXPECT(!nsc.sau_region_valid);

  const Attribution exempt = model.attribute(0x3040);
  EXPECT(exempt.state == SecurityState::Exempt);
  EXPECT(exempt.idau_region == 9);
}

void test_tt_variants_and_mpu() {
  SauConfig sau;
  sau.enabled = true;
  sau.all_ns = true;
  sau.sregion = 8;
  sau.regions.push_back(SauRegion{2, 0x5000, 0x501F, false});

  IdauConfig idau;
  idau.default_state = IdauState::NS;
  idau.regions.push_back(IdauRegion{0x4000, 0x4FFF, IdauState::NS, 7});

  MpuConfig mpu;
  mpu.enabled = true;
  MpuRegion ns = rw_region(0x4000, 0x4FFF, false, 3, true);
  ns.unprivileged.write = false;
  mpu.regions.push_back(ns);
  mpu.regions.push_back(rw_region(0x5000, 0x501F, true, 5, true));

  SecurityModel model(sau, idau, mpu);
  const auto tt = model.test_target(0x4000, TtVariant::TT);
  EXPECT(!tt.S);
  EXPECT(tt.NSR);
  EXPECT(tt.NSRW);
  EXPECT(!tt.SR);
  EXPECT(!tt.SRW);
  EXPECT(tt.IRVALID);
  EXPECT(tt.IREGION == 7);
  EXPECT(tt.MPURVALID);
  EXPECT(tt.MPUREGION == 3);
  EXPECT(tt.read_ok);
  EXPECT(tt.readwrite_ok);

  const auto ttt = model.test_target(0x4000, TtVariant::TTT);
  EXPECT(ttt.NSR);
  EXPECT(!ttt.NSRW);
  EXPECT(!ttt.readwrite_ok);

  const auto tta = model.test_target(0x4000, TtVariant::TTA);
  EXPECT(tta.read_ok);
  EXPECT(tta.readwrite_ok);

  const auto secure_tt = model.test_target(0x5000, TtVariant::TT);
  EXPECT(secure_tt.S);
  EXPECT(secure_tt.SR);
  EXPECT(secure_tt.SRW);
  EXPECT(secure_tt.SRVALID);
  EXPECT(secure_tt.SREGION == 2);
  EXPECT(!secure_tt.NSR);

  const auto secure_tta = model.test_target(0x5000, TtVariant::TTA);
  EXPECT(secure_tta.S);
  EXPECT(!secure_tta.read_ok);

  const std::uint32_t encoded = tt.encode();
  EXPECT((encoded & 0xFFu) == 3u);
  EXPECT(((encoded >> 8u) & 0xFFu) == 0u);
  EXPECT((encoded & (1u << 16u)) != 0);
  EXPECT((encoded & (1u << 21u)) != 0);
  EXPECT((encoded & (1u << 23u)) != 0);
  EXPECT(((encoded >> 24u) & 0xFFu) == 7u);
}

void test_buffer_validation() {
  SauConfig sau;
  sau.enabled = true;
  sau.all_ns = true;
  sau.regions.push_back(SauRegion{0, 0x8000, 0x801F, false});

  IdauConfig idau;
  idau.default_state = IdauState::NS;

  MpuConfig mpu;
  mpu.enabled = true;
  mpu.regions.push_back(rw_region(0x6000, 0x7FFF, false, 1, true));
  mpu.regions.push_back(rw_region(0x9000, 0x9FFF, false, 2, false));

  SecurityModel model(sau, idau, mpu);
  const auto whole = model.check_non_secure_buffer(
      0x6000, 0x2000, Privilege::Unprivileged, BufferAccess::ReadWrite);
  EXPECT(whole.ok);

  const auto half_crossing = model.check_non_secure_buffer(
      0x7FF0, 0x20, Privilege::Unprivileged, BufferAccess::ReadWrite);
  EXPECT(!half_crossing.ok);
  EXPECT(half_crossing.error == BufferCheckError::NotNonSecure);
  EXPECT(half_crossing.failing_address == 0x8000u);
  EXPECT(half_crossing.failing_state == SecurityState::S);

  const auto read_only = model.check_non_secure_buffer(
      0x9000, 0x20, Privilege::Unprivileged, BufferAccess::Write);
  EXPECT(!read_only.ok);
  EXPECT(read_only.error == BufferCheckError::WriteDenied);

  const auto read_only_read = model.check_non_secure_buffer(
      0x9000, 0x20, Privilege::Unprivileged, BufferAccess::Read);
  EXPECT(read_only_read.ok);

  const auto overflow = model.check_non_secure_buffer(
      0xFFFFFFF0u, 0x20, Privilege::Privileged, BufferAccess::Read);
  EXPECT(!overflow.ok);
  EXPECT(overflow.error == BufferCheckError::Overflow);

  const auto zero_size = model.check_non_secure_buffer(
      0xFFFFFFF0u, 0, Privilege::Privileged, BufferAccess::Read);
  EXPECT(zero_size.ok);

  SecurityModel no_mpu_model(sau, idau);
  const auto end_before_wrap = no_mpu_model.check_non_secure_buffer(
      0xFFFFFF00u, 0xFFu, Privilege::Unprivileged, BufferAccess::Read);
  EXPECT(end_before_wrap.ok);
  const auto end_at_wrap = no_mpu_model.check_non_secure_buffer(
      0xFFFFFF00u, 0x100u, Privilege::Unprivileged, BufferAccess::Read);
  EXPECT(!end_at_wrap.ok);
  EXPECT(end_at_wrap.error == BufferCheckError::Overflow);

  IdauConfig exempt_idau;
  exempt_idau.default_state = IdauState::NS;
  exempt_idau.regions.push_back(
      IdauRegion{0x6000, 0x601F, IdauState::Exempt, 1});
  SecurityModel exempt_model(sau, exempt_idau, mpu);
  const auto exempt = exempt_model.check_non_secure_buffer(
      0x6000, 0x20, Privilege::Unprivileged, BufferAccess::Read);
  EXPECT(!exempt.ok);
  EXPECT(exempt.error == BufferCheckError::ExemptRegion);

  const auto exempt_tt = exempt_model.test_target(0x6000, TtVariant::TT);
  EXPECT(exempt_tt.attribution == SecurityState::Exempt);
  EXPECT(!exempt_tt.S);
  EXPECT(!exempt_tt.NSR);
  EXPECT(exempt_tt.read_ok);
  EXPECT(exempt_tt.IRVALID);
}

InstructionImage valid_image(std::uint32_t base,
                             std::uint16_t first_halfword) {
  InstructionImage image;
  image.base = base;
  image.bytes.assign(32, 0);
  image.bytes[0] = static_cast<std::uint8_t>(first_halfword);
  image.bytes[1] = static_cast<std::uint8_t>(first_halfword >> 8u);
  return image;
}

void test_nsc_audit() {
  IdauConfig idau;
  idau.default_state = IdauState::NS;
  SauConfig sau = sau_with_region(0x1000, 0x101F, true, true);
  SecurityModel model(sau, idau);

  const auto valid = model.audit_nsc(valid_image(0x1000, 0xE97F), {0x1000});
  EXPECT(valid.ok);
  EXPECT(valid.findings.empty());

  const auto missing_sg =
      model.audit_nsc(valid_image(0x1000, 0xBF00), {0x1000});
  EXPECT(!missing_sg.ok);
  EXPECT(has_finding(missing_sg, DiagnosticCode::NscEntryMissingSg));

  const auto unaligned =
      model.audit_nsc(valid_image(0x1000, 0xE97F), {0x1002});
  EXPECT(!unaligned.ok);
  EXPECT(has_finding(unaligned, DiagnosticCode::NscEntryUnaligned));

  MpuConfig writable_mpu;
  writable_mpu.enabled = true;
  writable_mpu.regions.push_back(rw_region(0x1000, 0x101F, true, 0, true));
  SecurityModel writable_model(sau, idau, writable_mpu);
  const auto writable =
      writable_model.audit_nsc(valid_image(0x1000, 0xE97F), {0x1000});
  EXPECT(!writable.ok);
  EXPECT(has_finding(writable, DiagnosticCode::NscRegionWritable));

  IdauConfig split_idau;
  split_idau.default_state = IdauState::NS;
  split_idau.regions.push_back(
      IdauRegion{0x2000, 0x200F, IdauState::NS, 0});
  split_idau.regions.push_back(
      IdauRegion{0x2010, 0x201F, IdauState::NSC, 1});
  SauConfig ns_default;
  ns_default.enabled = true;
  ns_default.all_ns = true;
  SecurityModel split_model(ns_default, split_idau);
  const auto mixed =
      split_model.audit_nsc(valid_image(0x2010, 0xE97F), {});
  EXPECT(!mixed.ok);
  EXPECT(has_finding(mixed, DiagnosticCode::NscSlotMixesNsAndNsc));
}

}  // namespace

int main() {
  test_little_endian_parse_and_validation();
  test_enable_allns_combinations();
  test_overlap_detection_and_degradation();
  test_sau_idau_merge();
  test_tt_variants_and_mpu();
  test_buffer_validation();
  test_nsc_audit();

  if (g_failures != 0) {
    std::cerr << g_failures << " test assertion(s) failed\n";
    return 1;
  }
  std::cout << "All ARMv8-M SAU/IDAU tests passed\n";
  return 0;
}
