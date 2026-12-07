// test_avr32_engine.cpp - AVR32 安全验证引擎单元测试（零第三方依赖）
//
// 覆盖：
//   1. 大端字节流解析与寄存器位级解码（MMUCR/TLBEHI/TLBELO/MCFG/SCFG/PRAS/SFR）
//   2. 四档页长（1KiB/4KiB/64KiB/1MiB）VPN/PFN 自然对齐与地址翻译
//   3. 四档页长多命中、混合页长多命中、ASID/G/M 匹配规则、写表冲突检测
//   4. 3 位 AP × Application/Supervisor × R/W/X 全矩阵
//   5. P1–P4 分段越权阻断、Supervisor 直映放行、段边界与跨段拆块
//   6. 跨页非对齐拆块核验、跨页失败传播、32 位地址回绕
//   7. HMATRIX 非特权配置写拦截、SFR 锁止路由、只读从机、特权从机、提交流程
//   8. 端到端字节流场景与畸形流健壮性

#include "avr32/avr32_engine.hpp"
#include "avr32/c_api.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

using namespace avr32sec;

namespace {

int g_checks = 0;
int g_failures = 0;

#define CHECK(cond)                                                          \
  do {                                                                       \
    ++g_checks;                                                              \
    if (!(cond)) {                                                           \
      ++g_failures;                                                          \
      std::printf("  [FAIL] %s:%d: CHECK(%s)\n", __FILE__, __LINE__, #cond); \
    }                                                                        \
  } while (0)

#define CHECK_EQ(a, b)                                                        \
  do {                                                                       \
    ++g_checks;                                                              \
    auto check_a_ = (a);                                                     \
    auto check_b_ = (b);                                                     \
    if (!(check_a_ == check_b_)) {                                           \
      ++g_failures;                                                         \
      std::printf("  [FAIL] %s:%d: %s == %s (0x%llx vs 0x%llx)\n",          \
                  __FILE__, __LINE__, #a, #b,                               \
                  static_cast<unsigned long long>(check_a_),               \
                  static_cast<unsigned long long>(check_b_));                \
    }                                                                        \
  } while (0)

#define CHECK_STR_EQ(a, b)                                                   \
  do {                                                                       \
    ++g_checks;                                                              \
    std::string check_sa_ = (a);                                             \
    const char *check_sb_ = (b);                                             \
    if (check_sa_ != check_sb_) {                                            \
      ++g_failures;                                                         \
      std::printf("  [FAIL] %s:%d: string \"%s\" != \"%s\"\n", __FILE__,    \
                  __LINE__, check_sa_.c_str(), check_sb_);                   \
    }                                                                        \
  } while (0)

#define RUN_TEST(fn)                                                          \
  do {                                                                       \
    std::printf("[RUN ] %s\n", #fn);                                         \
    fn();                                                                    \
  } while (0)

struct TlbSpec {
  uint32_t va = 0x80000000u;
  uint32_t pa = 0x10000000u;
  uint8_t asid = 1;
  uint8_t ap = 3;
  PageSize size = PageSize::KiB4;
  bool global = false;
  bool instruction = false;
  bool writable = true;
  bool dirty = false;
  bool cacheable = true;
  bool bufferable = false;
  bool valid = true;
};

void encodeTlb(const TlbSpec &spec, uint32_t &hi, uint32_t &lo) {
  hi = (spec.va & TLBEHI_VPN_MASK) | (spec.asid & TLBEHI_ASID_MASK) |
       (spec.instruction ? TLBEHI_I_BIT : 0u) |
       (spec.valid ? TLBEHI_V_BIT : 0u);
  lo = (spec.pa & TLBELO_PFN_MASK) | (spec.writable ? TLBELO_W_BIT : 0u) |
       (spec.dirty ? TLBELO_D_BIT : 0u) |
       (static_cast<uint32_t>(spec.size) << TLBELO_SZ_SHIFT) |
       ((spec.ap & 0x7u) << TLBELO_AP_SHIFT) |
       (spec.bufferable ? TLBELO_B_BIT : 0u) |
       (spec.global ? TLBELO_G_BIT : 0u) |
       (spec.cacheable ? TLBELO_C_BIT : 0u);
}

TlbWriteCheck loadTlb(Engine &engine, std::size_t index, const TlbSpec &spec) {
  uint32_t hi = 0;
  uint32_t lo = 0;
  encodeTlb(spec, hi, lo);
  return engine.installTlbEntry(index, hi, lo);
}

void enableMmu(Engine &engine, bool segment, bool shared) {
  uint32_t cr = MMUCR_E;
  if (segment) {
    cr |= MMUCR_S;
  }
  if (shared) {
    cr |= MMUCR_M;
  }
  engine.applyRegister(REG_MMUCR, cr);
}

uint32_t pageShift(PageSize size) {
  switch (size) {
  case PageSize::KiB1:
    return 10;
  case PageSize::KiB4:
    return 12;
  case PageSize::KiB64:
    return 16;
  case PageSize::MiB1:
    return 20;
  }
  return 10;
}

// ---------------------------------------------------------------------------
// 1. 字节流与寄存器解码
// ---------------------------------------------------------------------------
void test_big_endian_codec() {
  uint8_t buffer[8] = {};
  beStore16(buffer, 0x1234);
  beStore32(buffer + 2, 0xABCDEF01u);
  CHECK_EQ(beLoad16(buffer), 0x1234u);
  CHECK_EQ(beLoad32(buffer + 2), 0xABCDEF01u);
  CHECK_EQ(buffer[0], 0x12u);
  CHECK_EQ(buffer[1], 0x34u);
  CHECK_EQ(buffer[2], 0xABu);
  CHECK_EQ(buffer[4], 0xEFu);
  CHECK_EQ(buffer[5], 0x01u);
}

void test_mmucr_decode() {
  Engine engine;
  CHECK(!engine.mmu().enable);
  engine.applyRegister(REG_MMUCR, MMUCR_E | MMUCR_M | MMUCR_I | MMUCR_N |
                                      MMUCR_S);
  const MmuControl &cr = engine.mmu();
  CHECK(cr.enable);
  CHECK(cr.shared);
  CHECK(cr.mmuI);
  CHECK(cr.mmuN);
  CHECK(cr.segment);
  CHECK_EQ(cr.raw, 0x1Fu);
  CHECK_EQ(engine.readRegister(REG_MMUCR), 0x1Fu);

  engine.applyRegister(REG_MMUCR, MMUCR_E | MMUCR_S);
  CHECK(engine.mmu().enable);
  CHECK(engine.mmu().segment);
  CHECK(!engine.mmu().shared);
}

void test_tlb_register_bit_decode() {
  // 64KiB 对齐的 VA/PA，全部字段置位。
  const uint32_t hi = 0x80010000u | 0x55u | TLBEHI_I_BIT | TLBEHI_V_BIT;
  const uint32_t lo = 0x10010000u | TLBELO_W_BIT | TLBELO_D_BIT |
                      (static_cast<uint32_t>(PageSize::KiB64)
                       << TLBELO_SZ_SHIFT) |
                      (6u << TLBELO_AP_SHIFT) | TLBELO_B_BIT |
                      TLBELO_G_BIT | TLBELO_C_BIT;
  const TlbEntry entry = Engine::decodeTlbEntry(hi, lo);
  CHECK(entry.valid);
  CHECK(entry.instructionTag);
  CHECK_EQ(entry.asid, 0x55u);
  CHECK_EQ(entry.vaBase, 0x80010000u);
  CHECK_EQ(entry.paBase, 0x10010000u);
  CHECK(entry.cacheable);
  CHECK(entry.global);
  CHECK(entry.bufferable);
  CHECK(entry.dirty);
  CHECK(entry.writable);
  CHECK_EQ(entry.ap, 6u);
  CHECK(entry.size == PageSize::KiB64);
  CHECK(entry.alignmentValid);
  CHECK(entry.vpnAligned);
  CHECK(entry.pfnAligned);
  CHECK_EQ(pageBytes(entry.size), 64u * 1024u);
}

void test_hmatrix_register_decode() {
  Engine engine;
  engine.applyRegister(mcfgRegister(3), 0x00000005u); // ULBT=5
  engine.applyRegister(scfgRegister(2),
                       SCFG_WRITE_PROTECT | SCFG_PRIV_REQUIRED | 0x00010007u);
  engine.applyRegister(prasRegister(1), 0x12345678u);
  engine.applyRegister(REG_SFR_LOCK, 0x00000010u); // 锁定 S4
  engine.applyRegister(sfrRouteRegister(4), 0x00000002u);

  CHECK_EQ(engine.hmatrix().mcfg[3].ulbt, 5u);
  CHECK_EQ(engine.hmatrix().mcfg[3].raw, 0x5u);
  const SlaveConfig &scfg = engine.hmatrix().scfg[2];
  CHECK(scfg.writeProtect);
  CHECK(scfg.privRequired);
  CHECK_EQ(scfg.slotCycle, 0x07u);
  CHECK_EQ(scfg.defmstrType, 1u); // bits[17:16] of 0x00010007 -> 1
  CHECK_EQ(scfg.fixedDefmstr, 0u);
  const SlavePriority &pras = engine.hmatrix().pras[1];
  CHECK_EQ(pras.priority[0], 8u);
  CHECK_EQ(pras.priority[1], 7u);
  CHECK_EQ(pras.priority[2], 6u);
  CHECK_EQ(pras.priority[3], 5u);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 0x10u);
  CHECK_EQ(engine.hmatrix().sfrRoute[4], 0x2u);
  CHECK_EQ(engine.readRegister(scfgRegister(2)),
           SCFG_WRITE_PROTECT | SCFG_PRIV_REQUIRED | 0x00010007u);
}

void test_stream_writer_roundtrip() {
  StreamWriter writer;
  writer.addRegister(REG_MMUCR, 0x13u);
  TlbSpec tlb7;
  tlb7.va = 0x80000400u; // 1KiB 自然对齐
  tlb7.pa = 0x10000C00u;
  tlb7.asid = 1;
  tlb7.ap = 3;
  tlb7.size = PageSize::KiB1;
  uint32_t hi7 = 0;
  uint32_t lo7 = 0;
  encodeTlb(tlb7, hi7, lo7);
  writer.addRegister(tlbehiRegister(7), hi7);
  writer.addRegister(tlbeloRegister(7), lo7);
  writer.addRegister(scfgRegister(1), SCFG_WRITE_PROTECT);
  const std::vector<uint8_t> bytes = writer.finish();
  CHECK_EQ(bytes.size(), 12u + 4u * 7u);
  CHECK_EQ(std::memcmp(bytes.data(), "AV32", 4), 0);
  CHECK_EQ(beLoad16(bytes.data() + 4), STREAM_VERSION);
  CHECK_EQ(beLoad32(bytes.data() + 8), 4u);

  Engine engine;
  const LoadReport report = engine.loadStream(bytes);
  CHECK(report.ok);
  CHECK_EQ(report.records, 4u);
  CHECK_EQ(engine.mmu().raw, 0x13u);
  CHECK(engine.mmu().enable);
  CHECK(engine.mmu().segment);
  CHECK_EQ(engine.tlb()[7].vaBase, 0x80000400u);
  CHECK_EQ(engine.tlb()[7].paBase, 0x10000C00u);
  CHECK(engine.tlb()[7].valid);
  CHECK(engine.hmatrix().scfg[1].writeProtect);
}

// ---------------------------------------------------------------------------
// 2. 四档页长对齐与翻译
// ---------------------------------------------------------------------------
void test_four_page_sizes_translation() {
  const PageSize sizes[4] = {PageSize::KiB1, PageSize::KiB4,
                             PageSize::KiB64, PageSize::MiB1};
  for (PageSize size : sizes) {
    Engine engine;
    enableMmu(engine, false, false);
    const uint32_t bytes = pageBytes(size);
    const TlbSpec spec{0x80000000u, 0x10000000u, 7, 3, size};
    const TlbWriteCheck write = loadTlb(engine, 0, spec);
    CHECK(write.alignmentOk);
    CHECK(engine.tlb()[0].alignmentValid);
    CHECK_EQ(pageBytes(engine.tlb()[0].size), bytes);

    const uint32_t addr = 0x80000000u + bytes - 4u;
    const TranslationResult result =
        engine.translate(addr, AccessType::Read, PrivMode::Supervisor, 7);
    CHECK(result.allowed);
    CHECK_EQ(result.fault, FaultCode::None);
    CHECK_EQ(result.entryIndex, 0u);
    CHECK_EQ(result.pa, 0x10000000u + bytes - 4u);

    const AccessResult access =
        engine.checkAccess(addr, 4, AccessType::Read, PrivMode::Supervisor, 7);
    CHECK(access.allowed);
    CHECK_EQ(access.chunks.size(), 1u);
    CHECK_EQ(access.firstPhysical, 0x10000000u + bytes - 4u);
  }
}

void test_alignment_violation_rejected() {
  // 4KiB/64KiB/1MiB 各构造 VPN 或 PFN 低位非零的越界对齐条目。
  const PageSize sizes[3] = {PageSize::KiB4, PageSize::KiB64,
                             PageSize::MiB1};
  for (PageSize size : sizes) {
    const uint32_t shift = pageShift(size);
    const uint32_t badBit = 1u << (shift - 1);

    {
      Engine engine;
      enableMmu(engine, false, false);
      TlbSpec spec;
      spec.size = size;
      spec.va = 0x80000000u | badBit; // VPN 未按页长对齐
      const TlbWriteCheck check = loadTlb(engine, 0, spec);
      CHECK(!check.alignmentOk);
      CHECK_EQ(check.alignmentFault, FaultCode::TlbAlignment);
      CHECK(!engine.tlb()[0].vpnAligned);
      CHECK(!engine.tlb()[0].alignmentValid);
      const TranslationResult result =
          engine.translate(0x80000000u, AccessType::Read,
                            PrivMode::Supervisor, 1);
      CHECK(!result.allowed); // 坏条目被排除，fail-closed
    }
    {
      Engine engine;
      enableMmu(engine, false, false);
      TlbSpec spec;
      spec.size = size;
      spec.pa = 0x10000000u | badBit; // PFN 未按页长对齐
      const TlbWriteCheck check = loadTlb(engine, 1, spec);
      CHECK(!check.alignmentOk);
      CHECK(!engine.tlb()[1].pfnAligned);
    }
  }

  // 1KiB 页长：VPN 字段天然 1KiB 对齐，任意 VPN 值均合法。
  Engine engine;
  enableMmu(engine, false, false);
  TlbSpec spec;
  spec.size = PageSize::KiB1;
  spec.va = 0x80000400u; // 1KiB 对齐
  spec.pa = 0x10000C00u;
  const TlbWriteCheck check = loadTlb(engine, 0, spec);
  CHECK(check.alignmentOk);
  CHECK(engine.tlb()[0].alignmentValid);
}

void test_stream_reports_alignment_error() {
  StreamWriter writer;
  writer.addRegister(REG_MMUCR, MMUCR_E);
  // 4KiB 条目但 VPN 置 bit11（未 4KiB 对齐）
  const uint32_t badHi = 0x80000800u | TLBEHI_V_BIT | 0x01u;
  const uint32_t goodLo = 0x10000000u |
                          (static_cast<uint32_t>(PageSize::KiB4)
                           << TLBELO_SZ_SHIFT) |
                          (3u << TLBELO_AP_SHIFT);
  writer.addRegister(tlbehiRegister(0), badHi);
  writer.addRegister(tlbeloRegister(0), goodLo);
  Engine engine;
  const LoadReport report = engine.loadStream(writer.finish());
  CHECK(report.ok);
  CHECK(report.hasError());
  bool foundAlignmentDiag = false;
  for (const Diagnostic &diag : report.diagnostics) {
    if (diag.severity == Diagnostic::Error &&
        diag.regId == tlbehiRegister(0) &&
        diag.message.find("对齐") != std::string::npos) {
      foundAlignmentDiag = true;
    }
  }
  CHECK(foundAlignmentDiag);
}

// ---------------------------------------------------------------------------
// 3. 多命中冲突（四档页长 + 混合页长 + ASID/G/M + 写表路径）
// ---------------------------------------------------------------------------
void test_multihit_for_each_page_size() {
  const PageSize sizes[4] = {PageSize::KiB1, PageSize::KiB4,
                             PageSize::KiB64, PageSize::MiB1};
  for (PageSize size : sizes) {
    Engine engine;
    enableMmu(engine, false, false);
    const uint32_t bytes = pageBytes(size);
    TlbSpec a;
    a.size = size;
    a.asid = 11;
    a.pa = 0x10000000u;
    TlbSpec b = a;
    b.pa = 0x20000000u;
    const TlbWriteCheck wa = loadTlb(engine, 0, a);
    const TlbWriteCheck wb = loadTlb(engine, 1, b);
    CHECK(wa.alignmentOk);
    CHECK(wb.alignmentOk);

    const uint32_t addr = 0x80000000u + bytes / 2u;
    const TranslationResult result =
        engine.translate(addr, AccessType::Read, PrivMode::Supervisor, 11);
    CHECK(!result.allowed);
    CHECK_EQ(result.fault, FaultCode::TlbMultiHit);
    CHECK_EQ(result.candidates.size(), 2u);
    CHECK_EQ(result.candidates[0], 0u);
    CHECK_EQ(result.candidates[1], 1u);

    const AccessResult access =
        engine.checkAccess(addr, 4, AccessType::Read, PrivMode::Supervisor, 11);
    CHECK(!access.allowed);
    CHECK_EQ(access.fault, FaultCode::TlbMultiHit);
    CHECK_EQ(access.multiHitIndices.size(), 2u);

    const std::vector<TlbConflictPair> conflicts =
        engine.analyzeTlbConflicts();
    CHECK(!conflicts.empty());
    bool pairFound = false;
    for (const TlbConflictPair &pair : conflicts) {
      if (pair.first == 0 && pair.second == 1) {
        pairFound = true;
      }
    }
    CHECK(pairFound);
  }
}

void test_mixed_page_size_multihit() {
  Engine engine;
  enableMmu(engine, false, false);
  // 槽0：1MiB 大页覆盖 0x80000000..0x80100000
  TlbSpec big;
  big.size = PageSize::MiB1;
  big.va = 0x80000000u;
  big.pa = 0x10000000u;
  big.asid = 1;
  big.ap = 3;
  loadTlb(engine, 0, big);
  // 槽1：4KiB 小页位于 0x80001000
  TlbSpec small;
  small.size = PageSize::KiB4;
  small.va = 0x80001000u;
  small.pa = 0x20001000u;
  small.asid = 1;
  small.ap = 3;
  loadTlb(engine, 1, small);

  // 落在小页内 -> 两条混合页长条目同时命中
  const TranslationResult conflict = engine.translate(
      0x80001234u, AccessType::Read, PrivMode::Application, 1);
  CHECK_EQ(conflict.fault, FaultCode::TlbMultiHit);
  CHECK_EQ(conflict.candidates.size(), 2u);

  // 落在大页但不在小页内 -> 仅大页命中，翻译正确
  const TranslationResult onlyBig = engine.translate(
      0x80000500u, AccessType::Read, PrivMode::Application, 1);
  CHECK(onlyBig.allowed);
  CHECK_EQ(onlyBig.entryIndex, 0u);
  CHECK_EQ(onlyBig.pa, 0x10000500u);

  // 大页末端附近（仍在 1MiB 内、远离小页）
  const TranslationResult tail = engine.translate(
      0x800FFFF0u, AccessType::Read, PrivMode::Supervisor, 1);
  CHECK(tail.allowed);
  CHECK_EQ(tail.entryIndex, 0u);
  CHECK_EQ(tail.pa, 0x100FFFF0u);
}

void test_global_bit_cross_asid_multihit() {
  Engine engine;
  enableMmu(engine, false, false);
  TlbSpec local;
  local.va = 0x80000000u;
  local.asid = 5;
  local.global = false;
  loadTlb(engine, 0, local);
  TlbSpec global;
  global.va = 0x80000000u;
  global.asid = 99;
  global.global = true;
  loadTlb(engine, 1, global);

  // 当前 ASID=5：本地条目匹配；G=1 全局条目跨 ASID 也匹配 -> 冲突
  const TranslationResult withGlobal = engine.translate(
      0x80000100u, AccessType::Read, PrivMode::Supervisor, 5);
  CHECK_EQ(withGlobal.fault, FaultCode::TlbMultiHit);
  CHECK_EQ(withGlobal.candidates.size(), 2u);

  // 移除 G 后，ASID=5 只命中本地条目
  Engine engine2;
  enableMmu(engine2, false, false);
  TlbSpec local2 = local;
  loadTlb(engine2, 0, local2);
  TlbSpec nonGlobal = global;
  nonGlobal.global = false;
  loadTlb(engine2, 1, nonGlobal);
  const TranslationResult noGlobal = engine2.translate(
      0x80000100u, AccessType::Read, PrivMode::Supervisor, 5);
  CHECK(noGlobal.allowed);
  CHECK_EQ(noGlobal.entryIndex, 0u);

  // ASID=7 时本地不匹配、非全局条目也不匹配 -> miss
  const TranslationResult miss = engine2.translate(
      0x80000100u, AccessType::Read, PrivMode::Supervisor, 7);
  CHECK_EQ(miss.fault, FaultCode::TlbMiss);
}

void test_asid_isolation_and_shared_mode() {
  Engine engine;
  enableMmu(engine, false, false); // M=0：ASID 严格隔离
  TlbSpec a;
  a.asid = 1;
  loadTlb(engine, 0, a);
  TlbSpec b = a;
  b.asid = 2;
  b.pa = 0x20000000u;
  loadTlb(engine, 1, b);

  CHECK_EQ(engine.matchesAt(0x80000000u, 1).size(), 1u);
  CHECK_EQ(engine.matchesAt(0x80000000u, 2).size(), 1u);
  CHECK_EQ(engine.matchesAt(0x80000000u, 3).size(), 0u);

  // M=1 共享模式：ASID 域合并 -> 多命中
  Engine shared;
  enableMmu(shared, false, true);
  loadTlb(shared, 0, a);
  loadTlb(shared, 1, b);
  const TranslationResult result = shared.translate(
      0x80000000u, AccessType::Read, PrivMode::Supervisor, 3);
  CHECK_EQ(result.fault, FaultCode::TlbMultiHit);
}

void test_write_table_path_conflict_detection() {
  Engine engine;
  enableMmu(engine, false, false);
  TlbSpec existing;
  existing.asid = 1;
  loadTlb(engine, 0, existing);

  // 候选写入槽 5，与槽 0 同地址/ASID 同页长 -> 写表路径检出冲突
  TlbSpec candidate;
  candidate.asid = 1;
  candidate.pa = 0x30000000u;
  uint32_t hi = 0;
  uint32_t lo = 0;
  encodeTlb(candidate, hi, lo);
  const TlbWriteCheck check = engine.checkTlbWrite(5, hi, lo);
  CHECK(check.alignmentOk);
  CHECK_EQ(check.conflictIndices.size(), 1u);
  CHECK_EQ(check.conflictIndices[0], 0u);

  const TlbWriteCheck installed = engine.installTlbEntry(5, hi, lo);
  CHECK_EQ(installed.conflictIndices.size(), 1u);
  const std::vector<TlbConflictPair> conflicts = engine.analyzeTlbConflicts();
  CHECK_EQ(conflicts.size(), 1u);

  // 不同 ASID 且无 G：写表不报告冲突
  Engine other;
  enableMmu(other, false, false);
  loadTlb(other, 0, existing);
  TlbSpec far;
  far.asid = 42;
  uint32_t hi2 = 0;
  uint32_t lo2 = 0;
  encodeTlb(far, hi2, lo2);
  const TlbWriteCheck check2 = other.checkTlbWrite(3, hi2, lo2);
  CHECK(check2.conflictIndices.empty());
}

// ---------------------------------------------------------------------------
// 4. AP 权限矩阵
// ---------------------------------------------------------------------------
void test_ap_matrix_exhaustive() {
  // 独立于引擎实现的规格矩阵：[AP][PrivMode(Application=0,Supervisor=1)]
  // [Access(Read=0,Write=1,Execute=2)]，与 README/头文件中的裁决表一致。
  static const bool kExpected[8][2][3] = {
      // 每行依次为 {Application[R,W,X], Supervisor[R,W,X]}
      {{false, false, false}, {false, false, false}}, // AP000
      {{false, false, false}, {true, true, false}},    // AP001
      {{true, false, false}, {true, true, false}},     // AP010
      {{true, true, false}, {true, true, false}},      // AP011
      {{false, false, false}, {true, false, true}},   // AP100
      {{true, false, true}, {true, false, true}},      // AP101
      {{true, false, false}, {true, false, false}},    // AP110
      {{true, true, true}, {true, true, true}},        // AP111
  };

  for (uint8_t ap = 0; ap <= 7; ++ap) {
    Engine engine;
    enableMmu(engine, false, false);
    TlbSpec spec;
    spec.ap = ap;
    spec.asid = 1;
    spec.writable = true;
    loadTlb(engine, 0, spec);

    const PrivMode modes[2] = {PrivMode::Application, PrivMode::Supervisor};
    const AccessType accesses[3] = {AccessType::Read, AccessType::Write,
                                    AccessType::Execute};
    for (PrivMode mode : modes) {
      for (AccessType access : accesses) {
        const bool expected =
            kExpected[ap][static_cast<unsigned>(mode)]
                      [static_cast<unsigned>(access)];
        CHECK_EQ(apAllows(ap, mode, access), expected);
        const TranslationResult result =
            engine.translate(0x80000100u, access, mode, 1);
        CHECK_EQ(result.allowed, expected);
        if (expected) {
          CHECK_EQ(result.fault, FaultCode::None);
        } else {
          CHECK_EQ(result.fault, FaultCode::PermissionDenied);
        }
      }
    }
  }

  // 关键安全断言
  Engine kernelData; // AP=001：Supervisor RW，Application 全拒
  enableMmu(kernelData, false, false);
  TlbSpec kd;
  kd.ap = 1;
  loadTlb(kernelData, 0, kd);
  CHECK(kernelData.translate(0x80000000u, AccessType::Write,
                            PrivMode::Supervisor, 1).allowed);
  CHECK(!kernelData.translate(0x80000000u, AccessType::Read,
                             PrivMode::Application, 1).allowed);
  CHECK(!kernelData.translate(0x80000000u, AccessType::Execute,
                             PrivMode::Supervisor, 1).allowed); // AP1 无 X

  Engine userText; // AP=101：双方 RX
  enableMmu(userText, false, false);
  TlbSpec ut;
  ut.ap = 5;
  ut.writable = false;
  loadTlb(userText, 0, ut);
  CHECK(userText.translate(0x80000000u, AccessType::Execute,
                          PrivMode::Application, 1).allowed);
  CHECK(userText.translate(0x80000000u, AccessType::Read,
                          PrivMode::Application, 1).allowed);
  CHECK(!userText.translate(0x80000000u, AccessType::Write,
                            PrivMode::Application, 1).allowed);

  // 允许的写访问置 D 位（硬件脏位建模）
  Engine dirty;
  enableMmu(dirty, false, false);
  TlbSpec dw;
  dw.ap = 3;
  dw.dirty = false;
  loadTlb(dirty, 0, dw);
  CHECK(!dirty.tlb()[0].dirty);
  const AccessResult write = dirty.checkAccess(
      0x80000000u, 4, AccessType::Write, PrivMode::Supervisor, 1);
  CHECK(write.allowed);
  CHECK(dirty.tlb()[0].dirty);
  CHECK((dirty.readRegister(tlbeloRegister(0)) & TLBELO_D_BIT) != 0);
}

// ---------------------------------------------------------------------------
// 5. P1–P4 分段越权
// ---------------------------------------------------------------------------
void test_p1_to_p4_application_denied() {
  for (uint32_t segment = 1; segment <= 4; ++segment) {
    Engine engine;
    enableMmu(engine, true, false); // S=1
    const uint32_t base = segment * 0x10000000u;

    const TranslationResult read = engine.translate(
        base + 0x1234u, AccessType::Read, PrivMode::Application, 0);
    CHECK(!read.allowed);
    CHECK_EQ(read.fault, FaultCode::SegmentPrivilege);

    const TranslationResult write = engine.translate(
        base + 0x0FFFFFFCu, AccessType::Write, PrivMode::Application, 0);
    CHECK_EQ(write.fault, FaultCode::SegmentPrivilege);

    const AccessResult access = engine.checkAccess(
        base, 4, AccessType::Write, PrivMode::Application, 0);
    CHECK(!access.allowed);
    CHECK_EQ(access.fault, FaultCode::SegmentPrivilege);
  }
}

void test_p1_to_p4_supervisor_direct_allowed() {
  for (uint32_t segment = 1; segment <= 4; ++segment) {
    Engine engine;
    enableMmu(engine, true, false);
    const uint32_t base = segment * 0x10000000u;
    for (AccessType access :
         {AccessType::Read, AccessType::Write, AccessType::Execute}) {
      const TranslationResult result = engine.translate(
          base + 0x00001000u, access, PrivMode::Supervisor, 0);
      CHECK(result.allowed);
      CHECK(result.segmentDirect);
      CHECK_EQ(result.pa, base + 0x00001000u); // 物理直映 PA==VA
    }
    // 段内跨 4KiB 边界的多字节访问仍在同一特权直映段内
    const AccessResult cross = engine.checkAccess(
        base + 0x00001FFEu, 4, AccessType::Read, PrivMode::Supervisor, 0);
    CHECK(cross.allowed);
    CHECK(cross.crossedBoundary);
    CHECK_EQ(cross.chunks.size(), 2u);
  }
}

void test_segment_boundaries_and_switch() {
  // P1 下界邻接 P0（默认不在保护掩码）：不会触发分段越权，而走 TLB miss
  {
    Engine engine;
    enableMmu(engine, true, false);
    const TranslationResult belowP1 = engine.translate(
        0x0FFFFFFFu, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(belowP1.fault, FaultCode::TlbMiss); // P0 未被默认掩码保护
    const TranslationResult p1Start = engine.translate(
        0x10000000u, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(p1Start.fault, FaultCode::SegmentPrivilege);
  }
  // P4 上界邻接 P5（默认不在保护掩码）
  {
    Engine engine;
    enableMmu(engine, true, false);
    const TranslationResult aboveP4 = engine.translate(
        0x50000000u, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(aboveP4.fault, FaultCode::TlbMiss);
    const TranslationResult p4End = engine.translate(
        0x4FFFFFFFu, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(p4End.fault, FaultCode::SegmentPrivilege);
  }
  // S=0 时分段策略关闭：P1 地址可由 TLB 正常映射给 Application
  {
    Engine engine;
    enableMmu(engine, false, false);
    TlbSpec spec;
    spec.va = 0x10000000u;
    spec.pa = 0x10000000u;
    spec.asid = 0;
    spec.ap = 3;
    loadTlb(engine, 0, spec);
    const TranslationResult result = engine.translate(
        0x10000100u, AccessType::Read, PrivMode::Application, 0);
    CHECK(result.allowed);
    CHECK_EQ(result.entryIndex, 0u);
  }
  // 掩码可配置：关闭 P1–P4 保护后变为 TLB 裁决；扩展到 P0 后 P0 也阻断
  {
    Engine engine;
    enableMmu(engine, true, false);
    engine.setProtectedSegmentMask(0x00u);
    const TranslationResult unprotected = engine.translate(
        0x10000000u, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(unprotected.fault, FaultCode::TlbMiss);
    engine.setProtectedSegmentMask(0xFFu);
    const TranslationResult p0 = engine.translate(
        0x00000000u, AccessType::Read, PrivMode::Application, 0);
    CHECK_EQ(p0.fault, FaultCode::SegmentPrivilege);
  }
}

void test_cross_segment_split_verification() {
  Engine engine;
  enableMmu(engine, true, false);
  // 8 字节访问跨越 P3/P4 边界 0x40000000，Application 必被拆块核验拦截
  const AccessResult app = engine.checkAccess(
      0x3FFFFFFCu, 8, AccessType::Read, PrivMode::Application, 0);
  CHECK(!app.allowed);
  CHECK_EQ(app.fault, FaultCode::SegmentPrivilege);
  CHECK(!app.chunks.empty());
  CHECK_EQ(app.chunks[0].fault, FaultCode::SegmentPrivilege);
  // Supervisor 两段直映均放行，拆成两个块
  const AccessResult sup = engine.checkAccess(
      0x3FFFFFFCu, 8, AccessType::Read, PrivMode::Supervisor, 0);
  CHECK(sup.allowed);
  CHECK_EQ(sup.chunks.size(), 2u);
  CHECK(sup.chunks[0].pa == 0x3FFFFFFCu);
  CHECK(sup.chunks[1].pa == 0x40000000u);
}

// ---------------------------------------------------------------------------
// 6. 跨页拆块与地址回绕
// ---------------------------------------------------------------------------
void test_address_wrap_detection() {
  Engine engine;
  enableMmu(engine, false, false);
  const AccessResult wrap1 = engine.checkAccess(
      0xFFFFFFFCu, 8, AccessType::Read, PrivMode::Supervisor, 0);
  CHECK(wrap1.wrapped);
  CHECK(!wrap1.allowed);
  CHECK_EQ(wrap1.fault, FaultCode::AddressWrap);

  const AccessResult wrap2 = engine.checkAccess(
      0xFFFFFFFFu, 4, AccessType::Read, PrivMode::Supervisor, 0);
  CHECK(wrap2.wrapped);
  CHECK_EQ(wrap2.fault, FaultCode::AddressWrap);

  // 区间末端恰好等于 0x100000000 不算回绕（最后一页合法）。
  // 关闭 MMU（E=0）走恒等旁路，避免空 TLB 干扰回绕/对齐标记验证。
  engine.applyRegister(REG_MMUCR, 0);
  const AccessResult exactEnd = engine.checkAccess(
      0xFFFFF000u, 4096, AccessType::Read, PrivMode::Supervisor, 0);
  CHECK(!exactEnd.wrapped);
  CHECK(exactEnd.allowed); // E=0 旁路恒等

  const AccessResult zeroSize =
      engine.checkAccess(0x80000000u, 0, AccessType::Read,
                        PrivMode::Supervisor, 0);
  CHECK_EQ(zeroSize.fault, FaultCode::BadAccessSize);

  const AccessResult unaligned = engine.checkAccess(
      0x80000001u, 4, AccessType::Read, PrivMode::Supervisor, 0);
  CHECK(unaligned.unaligned);
  CHECK(unaligned.allowed); // 仅标记，拆块核验仍可完成
}

void test_cross_page_split_success_and_failure() {
  // 两个相邻 4KiB 页均映射且权限一致 -> 跨页访问拆两块成功
  {
    Engine engine;
    enableMmu(engine, false, false);
    TlbSpec p0;
    p0.va = 0x80001000u;
    p0.pa = 0x10001000u;
    p0.asid = 1;
    p0.ap = 3;
    loadTlb(engine, 0, p0);
    TlbSpec p1 = p0;
    p1.va = 0x80002000u;
    p1.pa = 0x10002000u;
    loadTlb(engine, 1, p1);

    const AccessResult result = engine.checkAccess(
        0x80001FFEu, 4, AccessType::Read, PrivMode::Supervisor, 1);
    CHECK(result.allowed);
    CHECK(result.crossedBoundary);
    CHECK_EQ(result.chunks.size(), 2u);
    CHECK_EQ(result.chunks[0].va, 0x80001FFEu);
    CHECK_EQ(result.chunks[0].bytes, 2u);
    CHECK_EQ(result.chunks[0].pa, 0x10001FFEu);
    CHECK_EQ(result.chunks[1].va, 0x80002000u);
    CHECK_EQ(result.chunks[1].bytes, 2u);
    CHECK_EQ(result.chunks[1].pa, 0x10002000u);
  }
  // 跨页进入未映射页 -> 第二块 TlbMiss，整体拒绝
  {
    Engine engine;
    enableMmu(engine, false, false);
    TlbSpec p0;
    p0.va = 0x80001000u;
    p0.pa = 0x10001000u;
    p0.asid = 1;
    loadTlb(engine, 0, p0);
    const AccessResult result = engine.checkAccess(
        0x80001FFEu, 4, AccessType::Read, PrivMode::Application, 1);
    CHECK(!result.allowed);
    CHECK_EQ(result.fault, FaultCode::TlbMiss);
    CHECK_EQ(result.chunks.size(), 2u);
    CHECK(result.chunks[0].ok);
    CHECK(!result.chunks[1].ok);
    CHECK_EQ(result.chunks[1].fault, FaultCode::TlbMiss);
  }
  // 跨页写：第一页 AP=3（App RW），第二页 AP=2（App 只读）-> 第二块权限故障
  {
    Engine engine;
    enableMmu(engine, false, false);
    TlbSpec p0;
    p0.va = 0x80001000u;
    p0.pa = 0x10001000u;
    p0.asid = 1;
    p0.ap = 3;
    loadTlb(engine, 0, p0);
    TlbSpec p1;
    p1.va = 0x80002000u;
    p1.pa = 0x10002000u;
    p1.asid = 1;
    p1.ap = 2; // Supervisor RW / Application R
    p1.writable = false;
    loadTlb(engine, 1, p1);
    const AccessResult result = engine.checkAccess(
        0x80001FFEu, 4, AccessType::Write, PrivMode::Application, 1);
    CHECK(!result.allowed);
    CHECK_EQ(result.fault, FaultCode::PermissionDenied);
    CHECK_EQ(result.chunks[1].fault, FaultCode::PermissionDenied);
  }
}

// ---------------------------------------------------------------------------
// 7. HMATRIX 防护与锁止
// ---------------------------------------------------------------------------
void test_hm_unprivileged_config_blocked() {
  Engine engine;
  const HmReg regs[5] = {HmReg::Mcfg, HmReg::Scfg, HmReg::Pras,
                          HmReg::SfrLock, HmReg::SfrRoute};
  for (HmReg reg : regs) {
    const uint8_t index = (reg == HmReg::SfrLock) ? 0 : 2;
    const HmatrixResult result = engine.checkConfigWrite(
        reg, index, /*master=*/4, PrivMode::Application, 0xDEADBEEFu);
    CHECK(!result.allowed);
    CHECK_EQ(result.fault, FaultCode::HmUnprivilegedConfig);
  }
  // Supervisor 写未锁定配置放行
  const HmatrixResult sup = engine.checkConfigWrite(
      HmReg::Scfg, 2, 0, PrivMode::Supervisor, SCFG_WRITE_PROTECT);
  CHECK(sup.allowed);
}

void test_hm_locked_route_tamper_blocked() {
  Engine engine;
  engine.applyRegister(REG_SFR_LOCK, 1u << 3); // 锁定 S3 路由

  const HmatrixResult scfg = engine.checkConfigWrite(
      HmReg::Scfg, 3, 0, PrivMode::Supervisor, SCFG_WRITE_PROTECT);
  CHECK(!scfg.allowed);
  CHECK_EQ(scfg.fault, FaultCode::HmRouteLocked);

  const HmatrixResult route = engine.checkConfigWrite(
      HmReg::SfrRoute, 3, 0, PrivMode::Supervisor, 0x2u);
  CHECK_EQ(route.fault, FaultCode::HmRouteLocked);

  const HmatrixResult pras = engine.checkConfigWrite(
      HmReg::Pras, 3, 0, PrivMode::Supervisor, 0x11111111u);
  CHECK_EQ(pras.fault, FaultCode::HmRouteLocked);

  // 未锁定从机 S2 的配置写对 Supervisor 放行
  const HmatrixResult unlocked = engine.checkConfigWrite(
      HmReg::Scfg, 2, 0, PrivMode::Supervisor, SCFG_WRITE_PROTECT);
  CHECK(unlocked.allowed);

  // 经提交路径尝试篡改锁定路由：状态保持不变
  const HmatrixResult commit = engine.commitConfigWrite(
      HmReg::Scfg, 3, 0, PrivMode::Supervisor, 0xFFFFFFFFu);
  CHECK(!commit.allowed);
  CHECK_EQ(commit.fault, FaultCode::HmRouteLocked);
  CHECK_EQ(engine.readRegister(scfgRegister(3)), 0u);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 1u << 3);
}

void test_hm_lock_commit_lifecycle() {
  Engine engine;
  // 可信 Supervisor 置锁 S5
  const HmatrixResult lock = engine.commitConfigWrite(
      HmReg::SfrLock, 0, 0, PrivMode::Supervisor, 1u << 5);
  CHECK(lock.allowed);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 1u << 5);

  // 非特权主控无法改锁
  const HmatrixResult appLock = engine.commitConfigWrite(
      HmReg::SfrLock, 0, 4, PrivMode::Application, 0u);
  CHECK_EQ(appLock.fault, FaultCode::HmUnprivilegedConfig);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 1u << 5);

  // 锁粘滞：Supervisor 也不能清除已置位锁
  const HmatrixResult clear = engine.commitConfigWrite(
      HmReg::SfrLock, 0, 0, PrivMode::Supervisor, 0u);
  CHECK_EQ(clear.fault, FaultCode::HmRouteLocked);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 1u << 5);

  // 锁定后 S5 路由配置不可改
  const HmatrixResult tamper = engine.commitConfigWrite(
      HmReg::SfrRoute, 5, 0, PrivMode::Supervisor, 0x1u);
  CHECK_EQ(tamper.fault, FaultCode::HmRouteLocked);
  CHECK_EQ(engine.readRegister(sfrRouteRegister(5)), 0u);
}

void test_hm_readonly_and_privileged_slaves() {
  Engine engine;
  engine.applyRegister(scfgRegister(0), SCFG_WRITE_PROTECT | 0x10u);
  engine.applyRegister(scfgRegister(4), SCFG_PRIV_REQUIRED | 0x08u);

  // 只读从机：读放行，任意主控写拒绝
  CHECK(engine.checkSlaveAccess(0, 3, PrivMode::Application,
                                AccessType::Read).allowed);
  const HmatrixResult appWrite = engine.checkSlaveAccess(
      0, 3, PrivMode::Application, AccessType::Write);
  CHECK(!appWrite.allowed);
  CHECK_EQ(appWrite.fault, FaultCode::HmReadOnlyWrite);
  const HmatrixResult supWrite = engine.checkSlaveAccess(
      0, 0, PrivMode::Supervisor, AccessType::Write);
  CHECK_EQ(supWrite.fault, FaultCode::HmReadOnlyWrite);

  // 特权从机：Application 任何访问拒绝，Supervisor 放行
  const HmatrixResult appRead = engine.checkSlaveAccess(
      4, 2, PrivMode::Application, AccessType::Read);
  CHECK_EQ(appRead.fault, FaultCode::HmSlavePrivilege);
  CHECK(engine.checkSlaveAccess(4, 0, PrivMode::Supervisor,
                                AccessType::Read).allowed);
  CHECK(engine.checkSlaveAccess(4, 0, PrivMode::Supervisor,
                                AccessType::Write).allowed);

  // 普通从机对 Application 读写放行
  CHECK(engine.checkSlaveAccess(7, 5, PrivMode::Application,
                                AccessType::Write).allowed);

  // 越界从机号
  const HmatrixResult bad = engine.checkSlaveAccess(
      16, 0, PrivMode::Supervisor, AccessType::Read);
  CHECK_EQ(bad.fault, FaultCode::HmUnknownTarget);
}

void test_hm_bus_transaction_dispatch() {
  Engine engine;
  engine.applyRegister(REG_SFR_LOCK, 1u << 2);
  BusTransaction tx;
  tx.masterId = 6;
  tx.mode = PrivMode::Application;
  tx.access = AccessType::Write;
  tx.config = true;
  tx.reg = HmReg::Scfg;
  tx.index = 2; // S2 已锁
  const HmatrixResult result = engine.checkTransaction(tx);
  // 特权检查先于锁：Application -> 非特权配置写
  CHECK_EQ(result.fault, FaultCode::HmUnprivilegedConfig);

  BusTransaction sup = tx;
  sup.mode = PrivMode::Supervisor;
  const HmatrixResult locked = engine.checkTransaction(sup);
  CHECK_EQ(locked.fault, FaultCode::HmRouteLocked);

  BusTransaction data;
  data.masterId = 1;
  data.mode = PrivMode::Application;
  data.access = AccessType::Write;
  data.config = false;
  data.slaveId = 0;
  engine.applyRegister(scfgRegister(0), SCFG_WRITE_PROTECT);
  CHECK_EQ(engine.checkTransaction(data).fault, FaultCode::HmReadOnlyWrite);
}

void test_hm_stream_attack_replay() {
  StreamWriter writer;
  writer.addRegister(scfgRegister(3), 0x00000000u);
  writer.addRegister(REG_SFR_LOCK, 1u << 3);
  writer.addHmConfigEvent(4, PrivMode::Application, scfgRegister(3),
                            SCFG_WRITE_PROTECT);
  writer.addHmConfigEvent(0, PrivMode::Supervisor, sfrRouteRegister(3),
                           0x2u);
  Engine engine;
  const LoadReport report = engine.loadStream(writer.finish());
  CHECK(report.ok);
  CHECK_EQ(report.events.size(), 2u);
  CHECK(!report.events[0].allowed);
  CHECK_EQ(report.events[0].fault, FaultCode::HmUnprivilegedConfig);
  CHECK(!report.events[1].allowed);
  CHECK_EQ(report.events[1].fault, FaultCode::HmRouteLocked);
}

// ---------------------------------------------------------------------------
// 8. 端到端与畸形流
// ---------------------------------------------------------------------------
void test_end_to_end_security_image() {
  StreamWriter writer;
  writer.addRegister(REG_MMUCR, MMUCR_E | MMUCR_M | MMUCR_S);
  writer.addRegister(tlbehiRegister(0),
                     0x80000000u | 5u | TLBEHI_V_BIT);
  writer.addRegister(tlbeloRegister(0),
                     0x10000000u | TLBELO_W_BIT |
                         (static_cast<uint32_t>(PageSize::KiB4)
                          << TLBELO_SZ_SHIFT) |
                         (3u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);
  writer.addRegister(tlbehiRegister(1),
                     0x80010000u | 5u | TLBEHI_I_BIT | TLBEHI_V_BIT);
  writer.addRegister(tlbeloRegister(1),
                     0x10010000u |
                         (static_cast<uint32_t>(PageSize::KiB64)
                          << TLBELO_SZ_SHIFT) |
                         (5u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);
  writer.addRegister(scfgRegister(0), SCFG_WRITE_PROTECT);
  writer.addRegister(scfgRegister(2), SCFG_PRIV_REQUIRED);
  writer.addRegister(prasRegister(1), 0x4567u);
  writer.addRegister(REG_SFR_LOCK, 1u << 3);
  writer.addRegister(sfrRouteRegister(3), 0x2u);

  writer.addMemoryEvent(PrivMode::Application, AccessType::Read, 0,
                         0x80000123u, 4, 5);
  writer.addMemoryEvent(PrivMode::Application, AccessType::Write, 0,
                         0x20000000u, 4, 0); // P2
  writer.addHmConfigEvent(4, PrivMode::Application, scfgRegister(3),
                           SCFG_WRITE_PROTECT);
  writer.addHmConfigEvent(0, PrivMode::Supervisor, sfrRouteRegister(3), 0x1u);
  writer.addHmSlaveEvent(3, PrivMode::Application, AccessType::Write, 0,
                         0xFFF00000u);
  writer.addHmSlaveEvent(2, PrivMode::Application, AccessType::Read, 2,
                         0xFFF01000u); // S2 特权必需

  Engine engine;
  const LoadReport report = engine.loadStream(writer.finish());
  CHECK(report.ok);
  CHECK(!report.hasError());
  CHECK_EQ(report.events.size(), 6u);
  CHECK(report.events[0].allowed); // 用户页读
  CHECK_EQ(report.events[0].fault, FaultCode::None);
  CHECK(!report.events[1].allowed); // P2 分段越权
  CHECK_EQ(report.events[1].fault, FaultCode::SegmentPrivilege);
  CHECK_EQ(report.events[2].fault, FaultCode::HmUnprivilegedConfig);
  CHECK_EQ(report.events[3].fault, FaultCode::HmRouteLocked);
  CHECK_EQ(report.events[4].fault, FaultCode::HmReadOnlyWrite);
  CHECK_EQ(report.events[5].fault, FaultCode::HmSlavePrivilege);

  // 流加载后的直接复核
  const TranslationResult userRead = engine.translate(
      0x80000123u, AccessType::Read, PrivMode::Application, 5);
  CHECK(userRead.allowed);
  CHECK_EQ(userRead.pa, 0x10000123u);
  const TranslationResult userExec = engine.translate(
      0x80010000u, AccessType::Execute, PrivMode::Application, 5);
  CHECK(userExec.allowed);
  CHECK_EQ(userExec.entryIndex, 1u);
  const TranslationResult p4 = engine.translate(
      0x40000000u, AccessType::Write, PrivMode::Application, 0);
  CHECK_EQ(p4.fault, FaultCode::SegmentPrivilege);
}

void test_malformed_streams() {
  {
    Engine engine;
    const LoadReport report = engine.loadStream(nullptr, 0);
    CHECK(!report.ok);
    CHECK(report.hasError());
  }
  {
    Engine engine;
    std::vector<uint8_t> bytes(16, 0);
    std::memcpy(bytes.data(), "XXXX", 4);
    const LoadReport report = engine.loadStream(bytes);
    CHECK(!report.ok);
    CHECK(report.diagnostics[0].message.find("魔数") != std::string::npos);
  }
  {
    Engine engine;
    std::vector<uint8_t> bytes(12, 0);
    std::memcpy(bytes.data(), "AV32", 4);
    beStore16(bytes.data() + 4, STREAM_VERSION + 1);
    const LoadReport report = engine.loadStream(bytes);
    CHECK(!report.ok);
  }
  {
    Engine engine;
    std::vector<uint8_t> bytes;
    bytes.insert(bytes.end(), STREAM_MAGIC, STREAM_MAGIC + 4);
    uint8_t header[8] = {};
    beStore16(header, STREAM_VERSION);
    beStore32(header + 4, 5); // 声明 5 条但无记录
    bytes.insert(bytes.end(), header, header + 8);
    const LoadReport report = engine.loadStream(bytes);
    CHECK(!report.ok);
  }
  {
    Engine engine;
    std::vector<uint8_t> bytes;
    bytes.insert(bytes.end(), STREAM_MAGIC, STREAM_MAGIC + 4);
    uint8_t header[8] = {};
    beStore16(header, STREAM_VERSION);
    beStore32(header + 4, 1);
    bytes.insert(bytes.end(), header, header + 8);
    bytes.push_back(9); // 未知 kind
    const LoadReport report = engine.loadStream(bytes);
    CHECK(!report.ok);
  }
}

// ---------------------------------------------------------------------------
// 9. 稳定 C ABI 冒烟（宿主以 C 接口嵌入）
// ---------------------------------------------------------------------------
void test_c_api_smoke() {
  CHECK_EQ(avr32_tlb_entry_count(), 32);
  CHECK_EQ(avr32_hm_slave_count(), 16);
  CHECK(avr32_engine_create() != nullptr);
  CHECK_EQ(avr32_translate(nullptr, 0, 0, 0, 0, nullptr), -1);

  avr32_engine *handle = avr32_engine_create();
  CHECK(handle != nullptr);

  StreamWriter writer;
  writer.addRegister(REG_MMUCR, MMUCR_E);
  TlbSpec spec;
  spec.va = 0x80000000u;
  spec.pa = 0x10000000u;
  spec.asid = 1;
  spec.ap = 3;
  spec.size = PageSize::KiB4;
  uint32_t hi = 0;
  uint32_t lo = 0;
  encodeTlb(spec, hi, lo);
  writer.addRegister(tlbehiRegister(0), hi);
  writer.addRegister(tlbeloRegister(0), lo);
  writer.addRegister(REG_SFR_LOCK, 1u << 2);
  const std::vector<uint8_t> bytes = writer.finish();
  CHECK_EQ(avr32_load_stream(handle, bytes.data(), bytes.size()), 1);
  CHECK_EQ(avr32_load_stream(handle, nullptr, 0), -1);

  avr32_translation_t tr{};
  CHECK_EQ(avr32_translate(handle, 0x80000123u, /*Read=*/0,
                            /*Application=*/0, /*asid=*/1, &tr),
           0);
  CHECK_EQ(tr.allowed, 1);
  CHECK_EQ(tr.fault, 0);
  CHECK_EQ(tr.physical_address, 0x10000123u);
  CHECK_EQ(tr.entry_index, 0u);

  avr32_access_t ac{};
  CHECK_EQ(avr32_check_access(handle, 0x80000000u, 4, /*Write=*/1,
                             /*Supervisor=*/1, 1, &ac),
           0);
  CHECK_EQ(ac.allowed, 1);
  CHECK_EQ(ac.chunk_count, 1u);

  avr32_hm_result_t hm{};
  // Application 写 SCFG[2]（S2 已锁，但特权检查先行）
  CHECK_EQ(avr32_hm_check_config(handle, /*SCFG=*/1, 2, /*master=*/4,
                                  /*Application=*/0, 0x1u, &hm),
           0);
  CHECK_EQ(hm.allowed, 0);
  CHECK_EQ(hm.fault, static_cast<int>(FaultCode::HmUnprivilegedConfig));
  // Supervisor 写已锁定 S2 的 SCFG -> 锁止
  CHECK_EQ(avr32_hm_check_config(handle, 1, 2, 0, /*Supervisor=*/1, 0x1u,
                                  &hm),
           0);
  CHECK_EQ(hm.allowed, 0);
  CHECK_EQ(hm.fault, static_cast<int>(FaultCode::HmRouteLocked));
  // 从机数据访问：普通 S7 Application 读放行
  CHECK_EQ(avr32_hm_check_slave(handle, 7, 5, 0, 0, &hm), 0);
  CHECK_EQ(hm.allowed, 1);

  avr32_engine_destroy(handle);
  avr32_engine_destroy(nullptr); // 不应崩溃
}

void test_raw_register_image() {
  std::vector<uint8_t> image(Engine::RAW_IMAGE_SIZE, 0);
  // MMUCR = E | S
  beStore32(image.data() + 0, MMUCR_E | MMUCR_S);
  // TLB[0] @4：4KiB AP=3 ASID=1，VA 0x80000000 -> PA 0x10000000
  beStore32(image.data() + 4, 0x80000000u | 1u | TLBEHI_V_BIT);
  beStore32(image.data() + 8,
            0x10000000u | TLBELO_W_BIT |
                (static_cast<uint32_t>(PageSize::KiB4) << TLBELO_SZ_SHIFT) |
                (3u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);
  // TLB[1] @12：相邻 4KiB 页 VA 0x80001000 -> PA 0x10001000
  beStore32(image.data() + 12, 0x80001000u | 1u | TLBEHI_V_BIT);
  beStore32(image.data() + 16,
            0x10001000u | TLBELO_W_BIT |
                (static_cast<uint32_t>(PageSize::KiB4) << TLBELO_SZ_SHIFT) |
                (3u << TLBELO_AP_SHIFT) | TLBELO_C_BIT);
  // 布局：MMUCR@0；TLB@4(256B)；MCFG@260(64B)；SCFG@324(64B)；
  // PRAS@388(64B)；SFR_LOCK@452；SFR_ROUTE@456(64B)。
  // SCFG[3] @324+12 = 336：只读
  beStore32(image.data() + 324 + 3 * 4, SCFG_WRITE_PROTECT);
  // SFR_LOCK @452：锁定 S3
  beStore32(image.data() + 452, 1u << 3);

  Engine engine;
  const LoadReport report = engine.loadRawRegisterImage(image);
  CHECK(report.ok);
  CHECK(!report.hasError());
  CHECK_EQ(report.records,
           static_cast<std::size_t>(1 + 64 + 48 + 1 + 16));
  CHECK(engine.mmu().enable);
  CHECK(engine.mmu().segment);
  CHECK_EQ(engine.tlb()[0].vaBase, 0x80000000u);
  CHECK(engine.tlb()[0].alignmentValid);
  CHECK_EQ(engine.hmatrix().sfrLockMask, 1u << 3);
  CHECK(engine.hmatrix().scfg[3].writeProtect);

  const TranslationResult translated = engine.translate(
      0x80000100u, AccessType::Read, PrivMode::Application, 1);
  CHECK(translated.allowed);
  CHECK_EQ(translated.pa, 0x10000100u);

  const HmatrixResult locked = engine.checkConfigWrite(
      HmReg::Scfg, 3, 0, PrivMode::Supervisor, 0u);
  CHECK_EQ(locked.fault, FaultCode::HmRouteLocked);
  const HmatrixResult ro = engine.checkSlaveAccess(
      3, 2, PrivMode::Application, AccessType::Write);
  CHECK_EQ(ro.fault, FaultCode::HmReadOnlyWrite);

  const LoadReport truncated =
      engine.loadRawRegisterImage(std::vector<uint8_t>(100, 0));
  CHECK(!truncated.ok);
}

} // namespace

int main() {
  std::printf("== AVR32 MMU/HMATRIX 安全验证引擎单元测试 ==\n");
  RUN_TEST(test_big_endian_codec);
  RUN_TEST(test_mmucr_decode);
  RUN_TEST(test_tlb_register_bit_decode);
  RUN_TEST(test_hmatrix_register_decode);
  RUN_TEST(test_stream_writer_roundtrip);
  RUN_TEST(test_four_page_sizes_translation);
  RUN_TEST(test_alignment_violation_rejected);
  RUN_TEST(test_stream_reports_alignment_error);
  RUN_TEST(test_multihit_for_each_page_size);
  RUN_TEST(test_mixed_page_size_multihit);
  RUN_TEST(test_global_bit_cross_asid_multihit);
  RUN_TEST(test_asid_isolation_and_shared_mode);
  RUN_TEST(test_write_table_path_conflict_detection);
  RUN_TEST(test_ap_matrix_exhaustive);
  RUN_TEST(test_p1_to_p4_application_denied);
  RUN_TEST(test_p1_to_p4_supervisor_direct_allowed);
  RUN_TEST(test_segment_boundaries_and_switch);
  RUN_TEST(test_cross_segment_split_verification);
  RUN_TEST(test_address_wrap_detection);
  RUN_TEST(test_cross_page_split_success_and_failure);
  RUN_TEST(test_hm_unprivileged_config_blocked);
  RUN_TEST(test_hm_locked_route_tamper_blocked);
  RUN_TEST(test_hm_lock_commit_lifecycle);
  RUN_TEST(test_hm_readonly_and_privileged_slaves);
  RUN_TEST(test_hm_bus_transaction_dispatch);
  RUN_TEST(test_hm_stream_attack_replay);
  RUN_TEST(test_end_to_end_security_image);
  RUN_TEST(test_malformed_streams);
  RUN_TEST(test_c_api_smoke);
  RUN_TEST(test_raw_register_image);

  std::printf("\n== 结果: %d 项检查, %d 项失败 ==\n", g_checks, g_failures);
  return g_failures == 0 ? 0 : 1;
}
