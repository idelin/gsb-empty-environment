// avr32_engine.cpp - AVR32 MMU + HMATRIX 隔离验证引擎实现（C++17，零第三方依赖）

#include "avr32/avr32_engine.hpp"

#include <algorithm>
#include <cstring>
#include <sstream>
#include <utility>

namespace avr32sec {

namespace {

std::string hex32(uint32_t value) {
  std::ostringstream out;
  static const char digits[] = "0123456789ABCDEF";
  out << "0x";
  for (int i = 28; i >= 0; i -= 4) {
    out << digits[(value >> i) & 0xFu];
  }
  return out.str();
}

} // namespace

// ---------------------------------------------------------------------------
// 大端编解码
// ---------------------------------------------------------------------------
uint16_t beLoad16(const uint8_t *p) {
  return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t beLoad32(const uint8_t *p) {
  return (static_cast<uint32_t>(p[0]) << 24) |
         (static_cast<uint32_t>(p[1]) << 16) |
         (static_cast<uint32_t>(p[2]) << 8) |
         static_cast<uint32_t>(p[3]);
}

void beStore16(uint8_t *p, uint16_t value) {
  p[0] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  p[1] = static_cast<uint8_t>(value & 0xFFu);
}

void beStore32(uint8_t *p, uint32_t value) {
  p[0] = static_cast<uint8_t>((value >> 24) & 0xFFu);
  p[1] = static_cast<uint8_t>((value >> 16) & 0xFFu);
  p[2] = static_cast<uint8_t>((value >> 8) & 0xFFu);
  p[3] = static_cast<uint8_t>(value & 0xFFu);
}

// ---------------------------------------------------------------------------
// 页长 / 名称 / 故障名
// ---------------------------------------------------------------------------
uint32_t pageBytes(PageSize size) {
  switch (size) {
  case PageSize::KiB1:
    return 1u * 1024u;
  case PageSize::KiB4:
    return 4u * 1024u;
  case PageSize::KiB64:
    return 64u * 1024u;
  case PageSize::MiB1:
    return 1024u * 1024u;
  }
  return 1024u;
}

PageSize pageSizeFromCode(uint8_t code) {
  switch (code & 0x3u) {
  case 1:
    return PageSize::KiB4;
  case 2:
    return PageSize::KiB64;
  case 3:
    return PageSize::MiB1;
  case 0:
  default:
    return PageSize::KiB1;
  }
}

const char *pageSizeName(PageSize size) {
  switch (size) {
  case PageSize::KiB1:
    return "1KiB";
  case PageSize::KiB4:
    return "4KiB";
  case PageSize::KiB64:
    return "64KiB";
  case PageSize::MiB1:
    return "1MiB";
  }
  return "?";
}

const char *privModeName(PrivMode mode) {
  return mode == PrivMode::Supervisor ? "Supervisor" : "Application";
}

const char *accessTypeName(AccessType access) {
  switch (access) {
  case AccessType::Read:
    return "Read";
  case AccessType::Write:
    return "Write";
  case AccessType::Execute:
    return "Execute";
  }
  return "?";
}

const char *faultName(FaultCode code) {
  switch (code) {
  case FaultCode::None:
    return "None";
  case FaultCode::StreamBadMagic:
    return "StreamBadMagic";
  case FaultCode::StreamBadVersion:
    return "StreamBadVersion";
  case FaultCode::StreamTruncated:
    return "StreamTruncated";
  case FaultCode::StreamBadRecord:
    return "StreamBadRecord";
  case FaultCode::TlbAlignment:
    return "TlbAlignment";
  case FaultCode::TlbMiss:
    return "TlbMiss";
  case FaultCode::TlbMultiHit:
    return "TlbMultiHit";
  case FaultCode::PermissionDenied:
    return "PermissionDenied";
  case FaultCode::SegmentPrivilege:
    return "SegmentPrivilege";
  case FaultCode::AddressWrap:
    return "AddressWrap";
  case FaultCode::BadAccessSize:
    return "BadAccessSize";
  case FaultCode::HmUnprivilegedConfig:
    return "HmUnprivilegedConfig";
  case FaultCode::HmRouteLocked:
    return "HmRouteLocked";
  case FaultCode::HmReadOnlyWrite:
    return "HmReadOnlyWrite";
  case FaultCode::HmSlavePrivilege:
    return "HmSlavePrivilege";
  case FaultCode::HmUnknownTarget:
    return "HmUnknownTarget";
  case FaultCode::HmBadRegister:
    return "HmBadRegister";
  }
  return "UnknownFault";
}

// ---------------------------------------------------------------------------
// AP 权限矩阵（见头文件表）。位顺序：bit0=R bit1=W bit2=X。
// 下标为 [ap][PrivMode]：PrivMode::Application=0（每行第一个三元组），
// PrivMode::Supervisor=1（每行第二个三元组）。
// ---------------------------------------------------------------------------
namespace {
constexpr PermissionBits kApTable[8][2] = {
    // AP=000：全部拒绝
    {{false, false, false}, {false, false, false}},
    // AP=001：Application 无；Supervisor RW（内核数据页）
    {{false, false, false}, {true, true, false}},
    // AP=010：Application R；Supervisor RW（用户只读）
    {{true, false, false}, {true, true, false}},
    // AP=011：Application RW；Supervisor RW（用户数据页）
    {{true, true, false}, {true, true, false}},
    // AP=100：Application 无；Supervisor RX（内核代码页）
    {{false, false, false}, {true, false, true}},
    // AP=101：Supervisor RX；Application RX
    {{true, false, true}, {true, false, true}},
    // AP=110：Application R；Supervisor R（共享只读）
    {{true, false, false}, {true, false, false}},
    // AP=111：两者均 RWX
    {{true, true, true}, {true, true, true}},
};
} // namespace

PermissionBits apPermissions(uint8_t apCode, PrivMode mode) {
  return kApTable[apCode & 0x7u][static_cast<uint8_t>(mode)];
}

bool apAllows(uint8_t apCode, PrivMode mode, AccessType access) {
  const PermissionBits perm = apPermissions(apCode, mode);
  switch (access) {
  case AccessType::Read:
    return perm.read;
  case AccessType::Write:
    return perm.write;
  case AccessType::Execute:
    return perm.execute;
  }
  return false;
}

// ---------------------------------------------------------------------------
// LoadReport
// ---------------------------------------------------------------------------
void LoadReport::addDiagnostic(Diagnostic::Severity severity, uint16_t regId,
                               const std::string &message) {
  diagnostics.push_back({severity, regId, message});
}

bool LoadReport::hasError() const {
  for (const Diagnostic &diag : diagnostics) {
    if (diag.severity == Diagnostic::Error) {
      return true;
    }
  }
  return false;
}

// ---------------------------------------------------------------------------
// StreamWriter
// ---------------------------------------------------------------------------
StreamWriter::StreamWriter() = default;

void StreamWriter::appendRecord(const uint8_t *bytes, std::size_t length) {
  records_.insert(records_.end(), bytes, bytes + length);
  ++recordCount_;
}

void StreamWriter::addRegister(uint16_t regId, uint32_t value) {
  uint8_t record[7];
  record[0] = static_cast<uint8_t>(StreamKind::Register);
  beStore16(record + 1, regId);
  beStore32(record + 3, value);
  appendRecord(record, sizeof(record));
}

void StreamWriter::addMemoryEvent(PrivMode mode, AccessType access,
                                  uint16_t masterId, uint32_t address,
                                  uint16_t size, uint8_t asid) {
  uint8_t record[21] = {};
  record[0] = static_cast<uint8_t>(StreamKind::Event);
  record[1] = static_cast<uint8_t>(EventClass::Memory);
  record[2] = static_cast<uint8_t>(mode);
  record[3] = static_cast<uint8_t>(access);
  record[4] = 0;
  beStore16(record + 5, masterId);
  beStore32(record + 7, address);
  beStore16(record + 11, size);
  record[13] = asid;
  record[14] = 0;
  beStore16(record + 15, 0);
  beStore32(record + 17, 0);
  appendRecord(record, sizeof(record));
}

void StreamWriter::addHmSlaveEvent(uint16_t masterId, PrivMode mode,
                                   AccessType access, uint8_t slaveId,
                                   uint32_t address) {
  uint8_t record[21] = {};
  record[0] = static_cast<uint8_t>(StreamKind::Event);
  record[1] = static_cast<uint8_t>(EventClass::HmSlave);
  record[2] = static_cast<uint8_t>(mode);
  record[3] = static_cast<uint8_t>(access);
  beStore16(record + 5, masterId);
  beStore32(record + 7, address);
  beStore16(record + 11, 4);
  record[13] = 0;
  beStore16(record + 15, static_cast<uint16_t>(slaveId));
  beStore32(record + 17, 0);
  appendRecord(record, sizeof(record));
}

void StreamWriter::addHmConfigEvent(uint16_t masterId, PrivMode mode,
                                     uint16_t regId, uint32_t value) {
  uint8_t record[21] = {};
  record[0] = static_cast<uint8_t>(StreamKind::Event);
  record[1] = static_cast<uint8_t>(EventClass::HmConfig);
  record[2] = static_cast<uint8_t>(mode);
  record[3] = static_cast<uint8_t>(AccessType::Write);
  beStore16(record + 5, masterId);
  beStore32(record + 7, 0);
  beStore16(record + 11, 4);
  record[13] = 0;
  beStore16(record + 15, regId);
  beStore32(record + 17, value);
  appendRecord(record, sizeof(record));
}

std::vector<uint8_t> StreamWriter::finish() const {
  std::vector<uint8_t> out;
  out.reserve(12 + records_.size());
  out.insert(out.end(), STREAM_MAGIC, STREAM_MAGIC + 4);
  uint8_t header[8];
  beStore16(header + 0, STREAM_VERSION);
  beStore16(header + 2, 0);
  beStore32(header + 4, static_cast<uint32_t>(recordCount_));
  out.insert(out.end(), header, header + 8);
  out.insert(out.end(), records_.begin(), records_.end());
  return out;
}

// ---------------------------------------------------------------------------
// Engine 构造与寄存器解码
// ---------------------------------------------------------------------------
Engine::Engine() = default;

TlbEntry Engine::decodeTlbEntry(uint32_t tlbehi, uint32_t tlbelo) {
  TlbEntry entry;
  entry.hi = tlbehi;
  entry.lo = tlbelo;

  entry.valid = (tlbehi & TLBEHI_V_BIT) != 0;
  entry.instructionTag = (tlbehi & TLBEHI_I_BIT) != 0;
  entry.asid = static_cast<uint8_t>(tlbehi & TLBEHI_ASID_MASK);
  entry.vpnField = tlbehi & TLBEHI_VPN_MASK;
  entry.vaBase = entry.vpnField;

  entry.pfnField = tlbelo & TLBELO_PFN_MASK;
  entry.paBase = entry.pfnField;

  entry.cacheable = (tlbelo & TLBELO_C_BIT) != 0;
  entry.global = (tlbelo & TLBELO_G_BIT) != 0;
  entry.bufferable = (tlbelo & TLBELO_B_BIT) != 0;
  entry.ap = static_cast<uint8_t>((tlbelo & TLBELO_AP_MASK) >>
                                 TLBELO_AP_SHIFT);
  entry.size = pageSizeFromCode(
      static_cast<uint8_t>((tlbelo & TLBELO_SZ_MASK) >> TLBELO_SZ_SHIFT));
  entry.dirty = (tlbelo & TLBELO_D_BIT) != 0;
  entry.writable = (tlbelo & TLBELO_W_BIT) != 0;

  // 自然对齐校验：页长 2^k 时，VPN/PFN 字段中对应页内偏移的低位必须为 0。
  const uint32_t units = pageBytes(entry.size) >> 10; // 以 1KiB 为单位
  entry.alignmentMask = static_cast<uint32_t>(units - 1) << 10;
  entry.vpnAligned = (tlbehi & entry.alignmentMask) == 0;
  entry.pfnAligned = (tlbelo & entry.alignmentMask) == 0;
  entry.alignmentValid = entry.vpnAligned && entry.pfnAligned;
  return entry;
}

void Engine::decodeMmucr(uint32_t value) {
  mmu_.raw = value;
  mmu_.enable = (value & MMUCR_E) != 0;
  mmu_.shared = (value & MMUCR_M) != 0;
  mmu_.mmuI = (value & MMUCR_I) != 0;
  mmu_.mmuN = (value & MMUCR_N) != 0;
  mmu_.segment = (value & MMUCR_S) != 0;
}

void Engine::decodeScfg(uint8_t slave, uint32_t value) {
  SlaveConfig &config = hm_.scfg[slave];
  config.raw = value;
  config.slotCycle = static_cast<uint8_t>(value & SCFG_SLOT_CYCLE_MASK);
  config.defmstrType =
      static_cast<uint8_t>((value & SCFG_DEFMSTR_TYPE_MASK) >>
                           SCFG_DEFMSTR_TYPE_SHIFT);
  config.fixedDefmstr =
      static_cast<uint8_t>((value & SCFG_FIXED_DEFMSTR_MASK) >>
                           SCFG_FIXED_DEFMSTR_SHIFT);
  config.writeProtect = (value & SCFG_WRITE_PROTECT) != 0;
  config.privRequired = (value & SCFG_PRIV_REQUIRED) != 0;
}

void Engine::decodePras(uint8_t slave, uint32_t value) {
  SlavePriority &priority = hm_.pras[slave];
  priority.raw = value;
  for (std::size_t master = 0; master < priority.priority.size(); ++master) {
    priority.priority[master] =
        static_cast<uint8_t>((value >> (4 * master)) & 0xFu);
  }
}

bool Engine::hmRegisterId(uint16_t regId, HmReg &reg, uint8_t &index) {
  if (regId == REG_SFR_LOCK) {
    reg = HmReg::SfrLock;
    index = 0;
    return true;
  }
  if (regId >= REG_MCFG_BASE && regId < REG_MCFG_BASE + HM_MASTERS) {
    reg = HmReg::Mcfg;
    index = static_cast<uint8_t>(regId - REG_MCFG_BASE);
    return true;
  }
  if (regId >= REG_SCFG_BASE && regId < REG_SCFG_BASE + HM_SLAVES) {
    reg = HmReg::Scfg;
    index = static_cast<uint8_t>(regId - REG_SCFG_BASE);
    return true;
  }
  if (regId >= REG_PRAS_BASE && regId < REG_PRAS_BASE + HM_SLAVES) {
    reg = HmReg::Pras;
    index = static_cast<uint8_t>(regId - REG_PRAS_BASE);
    return true;
  }
  if (regId >= REG_SFR_ROUTE_BASE &&
      regId < REG_SFR_ROUTE_BASE + HM_SLAVES) {
    reg = HmReg::SfrRoute;
    index = static_cast<uint8_t>(regId - REG_SFR_ROUTE_BASE);
    return true;
  }
  return false;
}

void Engine::applyRegister(uint16_t regId, uint32_t value) {
  if (regId == REG_MMUCR) {
    decodeMmucr(value);
    return;
  }
  if (regId >= REG_TLBEHI_BASE && regId < REG_TLBEHI_BASE + TLB_ENTRIES) {
    const std::size_t index = regId - REG_TLBEHI_BASE;
    rawHi_[index] = value;
    tlb_[index] = decodeTlbEntry(value, rawLo_[index]);
    return;
  }
  if (regId >= REG_TLBELO_BASE && regId < REG_TLBELO_BASE + TLB_ENTRIES) {
    const std::size_t index = regId - REG_TLBELO_BASE;
    rawLo_[index] = value;
    tlb_[index] = decodeTlbEntry(rawHi_[index], value);
    return;
  }
  if (regId >= REG_MCFG_BASE && regId < REG_MCFG_BASE + HM_MASTERS) {
    const std::size_t index = regId - REG_MCFG_BASE;
    hm_.mcfg[index].raw = value;
    hm_.mcfg[index].ulbt = static_cast<uint8_t>(value & 0x7u);
    return;
  }
  if (regId >= REG_SCFG_BASE && regId < REG_SCFG_BASE + HM_SLAVES) {
    decodeScfg(static_cast<uint8_t>(regId - REG_SCFG_BASE), value);
    return;
  }
  if (regId >= REG_PRAS_BASE && regId < REG_PRAS_BASE + HM_SLAVES) {
    decodePras(static_cast<uint8_t>(regId - REG_PRAS_BASE), value);
    return;
  }
  if (regId == REG_SFR_LOCK) {
    hm_.sfrLockMask = value;
    return;
  }
  if (regId >= REG_SFR_ROUTE_BASE &&
      regId < REG_SFR_ROUTE_BASE + HM_SLAVES) {
    hm_.sfrRoute[regId - REG_SFR_ROUTE_BASE] = value;
    return;
  }
  // 未知寄存器在映像加载时由解析器记录诊断；宿主直接调用时静默忽略。
}

uint32_t Engine::readRegister(uint16_t regId) const {
  if (regId == REG_MMUCR) {
    return mmu_.raw;
  }
  if (regId >= REG_TLBEHI_BASE && regId < REG_TLBEHI_BASE + TLB_ENTRIES) {
    return rawHi_[regId - REG_TLBEHI_BASE];
  }
  if (regId >= REG_TLBELO_BASE && regId < REG_TLBELO_BASE + TLB_ENTRIES) {
    return rawLo_[regId - REG_TLBELO_BASE];
  }
  if (regId >= REG_MCFG_BASE && regId < REG_MCFG_BASE + HM_MASTERS) {
    return hm_.mcfg[regId - REG_MCFG_BASE].raw;
  }
  if (regId >= REG_SCFG_BASE && regId < REG_SCFG_BASE + HM_SLAVES) {
    return hm_.scfg[regId - REG_SCFG_BASE].raw;
  }
  if (regId >= REG_PRAS_BASE && regId < REG_PRAS_BASE + HM_SLAVES) {
    return hm_.pras[regId - REG_PRAS_BASE].raw;
  }
  if (regId == REG_SFR_LOCK) {
    return hm_.sfrLockMask;
  }
  if (regId >= REG_SFR_ROUTE_BASE &&
      regId < REG_SFR_ROUTE_BASE + HM_SLAVES) {
    return hm_.sfrRoute[regId - REG_SFR_ROUTE_BASE];
  }
  return 0;
}

void Engine::lockSlave(uint8_t slaveId) {
  if (slaveId < HM_SLAVES) {
    hm_.sfrLockMask |= (1u << slaveId);
  }
}

// ---------------------------------------------------------------------------
// 段映射
// ---------------------------------------------------------------------------
int Engine::segmentOf(uint32_t address) {
  if (address < 0x80000000u) {
    return static_cast<int>(address >> 28); // P0..P7，每段 256MiB
  }
  if (address < 0xA0000000u) {
    return 8; // U0 512MiB
  }
  if (address < 0xC0000000u) {
    return 9; // U1 512MiB
  }
  return 10; // U2 1GiB
}

const char *Engine::segmentName(int segmentIndex) {
  static const char *const names[] = {
      "P0", "P1", "P2", "P3", "P4", "P5", "P6", "P7", "U0", "U1", "U2"};
  if (segmentIndex < 0 || segmentIndex >= 11) {
    return "?";
  }
  return names[segmentIndex];
}

uint32_t Engine::segmentBase(int segmentIndex) {
  if (segmentIndex >= 0 && segmentIndex <= 7) {
    return static_cast<uint32_t>(segmentIndex) * 0x10000000u;
  }
  if (segmentIndex == 8) {
    return 0x80000000u;
  }
  if (segmentIndex == 9) {
    return 0xA0000000u;
  }
  if (segmentIndex == 10) {
    return 0xC0000000u;
  }
  return 0;
}

uint32_t Engine::segmentSize(int segmentIndex) {
  if (segmentIndex >= 0 && segmentIndex <= 7) {
    return 0x10000000u; // 256MiB
  }
  if (segmentIndex == 8 || segmentIndex == 9) {
    return 0x20000000u; // 512MiB
  }
  if (segmentIndex == 10) {
    return 0x40000000u; // 1GiB
  }
  return 0;
}

// ---------------------------------------------------------------------------
// TLB 匹配 / 冲突
// ---------------------------------------------------------------------------
std::vector<std::size_t> Engine::matchesAt(uint32_t virtualAddress,
                                            uint8_t asid) const {
  std::vector<std::size_t> matches;
  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    const TlbEntry &entry = tlb_[i];
    if (!entry.valid || !entry.alignmentValid) {
      continue;
    }
    // 页匹配比较页号位：基址掩码 = ~(页长-1)（如 4KiB -> 0xFFFFF000）。
    const uint32_t baseMask = 0xFFFFFFFFu ^ (pageBytes(entry.size) - 1u);
    if (((virtualAddress ^ entry.vaBase) & baseMask) != 0) {
      continue; // 地址不在该条目页覆盖范围内
    }
    const bool asidMatches =
        mmu_.shared || entry.global || (entry.asid == asid);
    if (!asidMatches) {
      continue;
    }
    matches.push_back(i);
  }
  return matches;
}

namespace {

bool intervalsOverlap(uint32_t baseA, PageSize sizeA, uint32_t baseB,
                      PageSize sizeB) {
  const uint64_t endA = static_cast<uint64_t>(baseA) + pageBytes(sizeA);
  const uint64_t endB = static_cast<uint64_t>(baseB) + pageBytes(sizeB);
  const uint64_t start = std::max(static_cast<uint64_t>(baseA),
                                  static_cast<uint64_t>(baseB));
  const uint64_t finish = std::min(endA, endB);
  return start < finish;
}

bool asidDomainsIntersect(const TlbEntry &a, const TlbEntry &b,
                          bool sharedMode) {
  return sharedMode || a.global || b.global || (a.asid == b.asid);
}

} // namespace

TlbWriteCheck Engine::checkTlbWrite(std::size_t index, uint32_t tlbehi,
                                    uint32_t tlbelo) const {
  TlbWriteCheck check;
  const TlbEntry candidate = decodeTlbEntry(tlbehi, tlbelo);
  if (!candidate.alignmentValid) {
    check.alignmentOk = false;
    check.alignmentFault = FaultCode::TlbAlignment;
    std::ostringstream out;
    out << "TLB 写表拒绝：SZ=" << pageSizeName(candidate.size)
        << " 自然对齐校验失败";
    if (!candidate.vpnAligned) {
      out << "，VPN 低位非零（hi=" << hex32(tlbehi)
          << "，要求掩码 " << hex32(candidate.alignmentMask) << "）";
    }
    if (!candidate.pfnAligned) {
      out << "，PFN 低位非零（lo=" << hex32(tlbelo)
          << "，要求掩码 " << hex32(candidate.alignmentMask) << "）";
    }
    check.alignmentDetail = out.str();
    return check;
  }
  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    if (i == index) {
      continue;
    }
    const TlbEntry &existing = tlb_[i];
    if (!existing.valid || !existing.alignmentValid) {
      continue;
    }
    if (intervalsOverlap(candidate.vaBase, candidate.size, existing.vaBase,
                         existing.size) &&
        asidDomainsIntersect(candidate, existing, mmu_.shared)) {
      check.conflictIndices.push_back(i);
    }
  }
  return check;
}

TlbWriteCheck Engine::installTlbEntry(std::size_t index, uint32_t tlbehi,
                                      uint32_t tlbelo) {
  if (index >= TLB_ENTRIES) {
    TlbWriteCheck bad;
    bad.alignmentOk = false;
    bad.alignmentFault = FaultCode::TlbAlignment;
    bad.alignmentDetail = "TLB 索引越界";
    return bad;
  }
  rawHi_[index] = tlbehi;
  rawLo_[index] = tlbelo;
  tlb_[index] = decodeTlbEntry(tlbehi, tlbelo);
  return checkTlbWrite(index, tlbehi, tlbelo);
}

std::vector<TlbConflictPair> Engine::analyzeTlbConflicts() const {
  std::vector<TlbConflictPair> pairs;
  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    const TlbEntry &a = tlb_[i];
    if (!a.valid || !a.alignmentValid) {
      continue;
    }
    for (std::size_t j = i + 1; j < TLB_ENTRIES; ++j) {
      const TlbEntry &b = tlb_[j];
      if (!b.valid || !b.alignmentValid) {
        continue;
      }
      if (!intervalsOverlap(a.vaBase, a.size, b.vaBase, b.size)) {
        continue;
      }
      if (!asidDomainsIntersect(a, b, mmu_.shared)) {
        continue;
      }
      TlbConflictPair pair;
      pair.first = i;
      pair.second = j;
      pair.asid = (a.asid == b.asid) ? a.asid : (a.global ? b.asid : a.asid);
      std::ostringstream out;
      out << "表项[" << i << "](" << pageSizeName(a.size) << ",ASID="
          << static_cast<unsigned>(a.asid)
          << (a.global ? ",G" : "") << ") 与表项[" << j << "]("
          << pageSizeName(b.size) << ",ASID="
          << static_cast<unsigned>(b.asid) << (b.global ? ",G" : "")
          << ") 地址区间相交且 ASID 域重叠";
      pair.reason = out.str();
      pairs.push_back(pair);
    }
  }
  return pairs;
}

// ---------------------------------------------------------------------------
// 地址翻译 + 权限裁决（单地址，纯查询）
// ---------------------------------------------------------------------------
TranslationResult Engine::translate(uint32_t virtualAddress, AccessType access,
                                    PrivMode mode, uint8_t asid) const {
  TranslationResult result;
  result.va = virtualAddress;

  // 1) 分段模式优先：P1..P4 为特权物理直映段，Application 一律阻断。
  if (mmu_.segment) {
    const int segment = segmentOf(virtualAddress);
    if (segment >= 0 && segment <= 7 &&
        (protectedSegmentMask_ & (1u << segment)) != 0) {
      if (mode == PrivMode::Application) {
        result.fault = FaultCode::SegmentPrivilege;
        result.detail =
            std::string("分段模式(MMUCR.S=1)下 Application 态禁止访问特权物理直映段 ") +
            std::string(segmentName(segment)) + "（基址 " +
            hex32(segmentBase(segment)) + "），VA=" + hex32(virtualAddress);
        return result;
      }
      result.allowed = true;
      result.segmentDirect = true;
      result.pa = virtualAddress; // 物理直映：PA == VA
      result.permissions = {true, true, true};
      result.fault = FaultCode::None;
      return result;
    }
  }

  // 2) MMU 未使能：TLB 旁路，恒等映射（分段策略已在上方处理）。
  if (!mmu_.enable) {
    result.allowed = true;
    result.mmuBypass = true;
    result.pa = virtualAddress;
    result.permissions = {true, true, true};
    result.fault = FaultCode::None;
    return result;
  }

  // 3) TLB 匹配（含 ASID / G / M 规则与多命中检测）。
  result.candidates = matchesAt(virtualAddress, asid);
  if (result.candidates.empty()) {
    result.fault = FaultCode::TlbMiss;
    result.detail = "TLB 未命中：VA=" + hex32(virtualAddress) +
                    " ASID=" + std::to_string(asid) +
                    "，无有效且对齐的匹配表项";
    return result;
  }
  if (result.candidates.size() > 1) {
    result.fault = FaultCode::TlbMultiHit;
    std::ostringstream out;
    out << "TLB 多命中冲突：VA=" << hex32(virtualAddress)
        << " ASID=" << std::to_string(asid) << "，匹配表项";
    for (std::size_t i = 0; i < result.candidates.size(); ++i) {
      const TlbEntry &entry = tlb_[result.candidates[i]];
      out << (i == 0 ? " [" : ", ") << result.candidates[i] << "("
          << pageSizeName(entry.size) << ",AP="
          << static_cast<unsigned>(entry.ap)
          << (entry.global ? ",G" : "") << ")";
    }
    out << "]";
    result.detail = out.str();
    return result;
  }

  const std::size_t index = result.candidates[0];
  const TlbEntry &entry = tlb_[index];
  result.entryIndex = index;
  result.entry = entry;

  if (!entry.alignmentValid) {
    result.fault = FaultCode::TlbAlignment;
    result.detail = "匹配表项 VPN/PFN 自然对齐校验失败（索引 " +
                    std::to_string(index) + "）";
    return result;
  }

  // 4) AP × 特权模式 × 访问类型 权限裁决。
  result.permissions = apPermissions(entry.ap, mode);
  if (!apAllows(entry.ap, mode, access)) {
    result.fault = FaultCode::PermissionDenied;
    std::ostringstream out;
    out << "权限裁决拒绝：" << privModeName(mode) << " "
        << accessTypeName(access) << " VA=" << hex32(virtualAddress)
        << " 命中 TLB[" << index << "] AP=" << static_cast<unsigned>(entry.ap)
        << "(" << pageSizeName(entry.size) << ")，该编码对当前模式不授予"
        << accessTypeName(access) << "权限";
    result.detail = out.str();
    return result;
  }

  const uint32_t offsetMask = pageBytes(entry.size) - 1u;
  result.pa = entry.paBase | (virtualAddress & offsetMask);
  result.allowed = true;
  result.fault = FaultCode::None;
  return result;
}

// ---------------------------------------------------------------------------
// 访存路径：回绕 + 拆块核验
// ---------------------------------------------------------------------------
AccessResult Engine::checkAccess(uint32_t virtualAddress, uint16_t sizeBytes,
                                  AccessType access, PrivMode mode,
                                  uint8_t asid) {
  AccessResult result;
  result.va = virtualAddress;
  result.size = sizeBytes;

  if (sizeBytes == 0) {
    result.fault = FaultCode::BadAccessSize;
    result.detail = "访存宽度为 0";
    return result;
  }

  const uint64_t endExclusive =
      static_cast<uint64_t>(virtualAddress) + sizeBytes;
  if (endExclusive > 0x100000000ULL) {
    result.wrapped = true;
    result.fault = FaultCode::AddressWrap;
    result.detail = "32 位地址回绕：区间 [" + hex32(virtualAddress) +
                    ", +" + std::to_string(sizeBytes) +
                    ") 末端=0x" + [&] {
                      std::ostringstream o;
                      o << std::hex << endExclusive;
                      return o.str();
                    }() + " 超出 0xFFFFFFFF";
    return result;
  }

  if ((sizeBytes & (sizeBytes - 1)) == 0) {
    result.unaligned = (virtualAddress % sizeBytes) != 0;
  }
  const uint32_t lastAddress = static_cast<uint32_t>(endExclusive - 1);
  result.crossedBoundary =
      (virtualAddress >> 12) != (lastAddress >> 12); // 跨 4KiB 页边界

  // 按 1KiB 最小页帧拆块：所有支持页长均为 1KiB 的整数倍且自然对齐，
  // 因此每个块必然完整落在某一档页/段内，可独立翻译与裁决。
  uint64_t cursor = virtualAddress;
  bool firstChunk = true;
  while (cursor < endExclusive) {
    const uint32_t chunkVa = static_cast<uint32_t>(cursor);
    const uint64_t frameEnd = (cursor & ~0x3FFULL) + 1024ULL;
    const uint64_t chunkEnd = std::min(endExclusive, frameEnd);
    const uint32_t chunkBytes = static_cast<uint32_t>(chunkEnd - cursor);

    const TranslationResult translated =
        translate(chunkVa, access, mode, asid);

    ChunkResult chunk;
    chunk.va = chunkVa;
    chunk.pa = translated.pa;
    chunk.bytes = chunkBytes;
    chunk.ok = translated.allowed;
    chunk.fault = translated.fault;
    chunk.entryIndex = translated.entryIndex;
    result.chunks.push_back(chunk);

    if (firstChunk) {
      result.firstPhysical = translated.pa;
      firstChunk = false;
    }

    if (!translated.allowed) {
      result.allowed = false;
      result.fault = translated.fault;
      result.detail = translated.detail;
      if (translated.fault == FaultCode::TlbMultiHit) {
        result.multiHitIndices = translated.candidates;
      }
      return result;
    }

    // 建模硬件 D 位：允许的写访问置脏对应表项。
    if (access == AccessType::Write &&
        translated.entryIndex != NO_ENTRY) {
      TlbEntry &entry = tlb_[translated.entryIndex];
      if (!entry.dirty) {
        entry.dirty = true;
        rawLo_[translated.entryIndex] |= TLBELO_D_BIT;
      }
    }

    cursor = chunkEnd;
  }

  result.allowed = true;
  result.fault = FaultCode::None;
  return result;
}

// ---------------------------------------------------------------------------
// HMATRIX 防护策略
// ---------------------------------------------------------------------------
HmatrixResult Engine::checkSlaveAccess(uint8_t slaveId, uint16_t masterId,
                                       PrivMode mode, AccessType access) const {
  HmatrixResult result;
  result.masterId = masterId;
  result.slaveId = slaveId;

  if (slaveId >= HM_SLAVES) {
    result.fault = FaultCode::HmUnknownTarget;
    result.detail = "HMATRIX 从机号越界：" + std::to_string(slaveId);
    return result;
  }

  const SlaveConfig &slave = hm_.scfg[slaveId];
  if (slave.privRequired && mode == PrivMode::Application) {
    result.fault = FaultCode::HmSlavePrivilege;
    result.detail = "非特权主控 master=" + std::to_string(masterId) +
                    "(" + privModeName(mode) + ") 访问要求 Supervisor 的从机 S" +
                    std::to_string(slaveId);
    return result;
  }
  if (access == AccessType::Write && slave.writeProtect) {
    result.fault = FaultCode::HmReadOnlyWrite;
    result.detail = "主控 master=" + std::to_string(masterId) +
                    "(" + privModeName(mode) + ") 越权写只读从机 S" +
                    std::to_string(slaveId) + "（SCFG.WP=1）";
    return result;
  }

  result.allowed = true;
  result.fault = FaultCode::None;
  return result;
}

HmatrixResult Engine::checkConfigWrite(HmReg reg, uint8_t index,
                                       uint16_t masterId, PrivMode mode,
                                       uint32_t value) const {
  HmatrixResult result;
  result.masterId = masterId;
  result.slaveId = (reg == HmReg::SfrLock) ? 0 : index;

  if (reg != HmReg::SfrLock && index >= HM_SLAVES &&
      reg != HmReg::Mcfg) {
    result.fault = FaultCode::HmUnknownTarget;
    result.detail = "HMATRIX 配置索引越界：" + std::to_string(index);
    return result;
  }
  if (reg == HmReg::Mcfg && index >= HM_MASTERS) {
    result.fault = FaultCode::HmUnknownTarget;
    result.detail = "MCFG 主控号越界：" + std::to_string(index);
    return result;
  }

  // 配置/SFR 寄存器仅允许 Supervisor（特权）主控写入。
  if (mode == PrivMode::Application) {
    result.fault = FaultCode::HmUnprivilegedConfig;
    result.detail = "非特权主控 master=" + std::to_string(masterId) +
                    "(Application) 试图写 HMATRIX/SFR 配置寄存器 reg=" +
                    std::to_string(static_cast<int>(reg)) + "[" +
                    std::to_string(index) + "] value=" + hex32(value) +
                    "，配置写被矩阵防护拦截";
    return result;
  }

  // SFR 锁位粘滞：已置位的锁定位不允许通过配置写清除。
  if (reg == HmReg::SfrLock) {
    const uint32_t cleared = hm_.sfrLockMask & ~value;
    if (cleared != 0) {
      result.fault = FaultCode::HmRouteLocked;
      result.detail = "SFR 锁位为粘滞锁，写 value=" + hex32(value) +
                      " 试图清除已锁定掩码 " + hex32(hm_.sfrLockMask) +
                      " 中的位 " + hex32(cleared);
      return result;
    }
    result.allowed = true;
    result.fault = FaultCode::None;
    return result;
  }

  // 从机路由/仲裁/配置类寄存器受 SFR 锁位保护：锁止后任何写都拒绝。
  const uint8_t slave = index;
  if ((reg == HmReg::Scfg || reg == HmReg::Pras ||
       reg == HmReg::SfrRoute) &&
      (hm_.sfrLockMask & (1u << slave)) != 0) {
    result.fault = FaultCode::HmRouteLocked;
    result.detail = "从机 S" + std::to_string(slave) +
                     " 的路由/配置已被受保护 SFR 锁位锁定（lockMask=" +
                     hex32(hm_.sfrLockMask) +
                     "），主控 master=" + std::to_string(masterId) +
                     " 写 reg=" + std::to_string(static_cast<int>(reg)) +
                     " 被锁止拦截";
    return result;
  }

  result.allowed = true;
  result.fault = FaultCode::None;
  return result;
}

HmatrixResult Engine::commitConfigWrite(HmReg reg, uint8_t index,
                                         uint16_t masterId, PrivMode mode,
                                         uint32_t value) {
  HmatrixResult verdict = checkConfigWrite(reg, index, masterId, mode, value);
  if (!verdict.allowed) {
    return verdict;
  }
  switch (reg) {
  case HmReg::Mcfg:
    applyRegister(mcfgRegister(index), value);
    break;
  case HmReg::Scfg:
    applyRegister(scfgRegister(index), value);
    break;
  case HmReg::Pras:
    applyRegister(prasRegister(index), value);
    break;
  case HmReg::SfrLock:
    applyRegister(REG_SFR_LOCK, value);
    break;
  case HmReg::SfrRoute:
    applyRegister(sfrRouteRegister(index), value);
    break;
  }
  return verdict;
}

HmatrixResult Engine::checkTransaction(const BusTransaction &transaction) const {
  if (transaction.config) {
    if (transaction.access != AccessType::Write) {
      HmatrixResult ok;
      ok.allowed = true;
      ok.fault = FaultCode::None;
      ok.masterId = transaction.masterId;
      return ok; // 配置寄存器读不触发篡改防护
    }
    return checkConfigWrite(transaction.reg, transaction.index,
                            transaction.masterId, transaction.mode,
                            transaction.value);
  }
  return checkSlaveAccess(transaction.slaveId, transaction.masterId,
                          transaction.mode, transaction.access);
}

// ---------------------------------------------------------------------------
// 字节流加载与事件重放
// ---------------------------------------------------------------------------
LoadReport Engine::loadStream(const std::vector<uint8_t> &bytes) {
  return loadStream(bytes.data(), bytes.size());
}

LoadReport Engine::loadStream(const uint8_t *data, std::size_t length) {
  LoadReport report;
  if (data == nullptr || length < 12) {
    report.ok = false;
    report.addDiagnostic(Diagnostic::Error, 0,
                         "字节流过短：需要 12 字节容器头，实际 " +
                             std::to_string(length) + " 字节");
    return report;
  }
  if (std::memcmp(data, STREAM_MAGIC, 4) != 0) {
    report.ok = false;
    report.addDiagnostic(Diagnostic::Error, 0, "魔数不匹配：期望 \"AV32\"");
    return report;
  }
  const uint16_t version = beLoad16(data + 4);
  if (version != STREAM_VERSION) {
    report.ok = false;
    report.addDiagnostic(Diagnostic::Error, 0,
                         "不支持的流版本：" + std::to_string(version));
    return report;
  }
  const uint32_t recordCount = beLoad32(data + 8);

  std::size_t offset = 12;
  for (uint32_t record = 0; record < recordCount; ++record) {
    if (offset >= length) {
      report.ok = false;
      report.addDiagnostic(Diagnostic::Error, 0,
                           "记录 " + std::to_string(record) + " 头部截断");
      return report;
    }
    const uint8_t kind = data[offset];

    if (kind == static_cast<uint8_t>(StreamKind::Register)) {
      if (offset + 7 > length) {
        report.ok = false;
        report.addDiagnostic(Diagnostic::Error, 0,
                             "寄存器记录 " + std::to_string(record) + " 截断");
        return report;
      }
      const uint16_t regId = beLoad16(data + offset + 1);
      const uint32_t value = beLoad32(data + offset + 3);
      applyRegister(regId, value);
      ++report.records;
      offset += 7;
    } else if (kind == static_cast<uint8_t>(StreamKind::Event)) {
      if (offset + 21 > length) {
        report.ok = false;
        report.addDiagnostic(Diagnostic::Error, 0,
                             "事件记录 " + std::to_string(record) + " 截断");
        return report;
      }
      const uint8_t eventClass = data[offset + 1];
      const PrivMode mode =
          data[offset + 2] == static_cast<uint8_t>(PrivMode::Supervisor)
              ? PrivMode::Supervisor
              : PrivMode::Application;
      const AccessType access =
          static_cast<AccessType>(std::min<uint8_t>(data[offset + 3], 2));
      const uint16_t masterId = beLoad16(data + offset + 5);
      const uint32_t address = beLoad32(data + offset + 7);
      const uint16_t size = beLoad16(data + offset + 11);
      const uint8_t asid = data[offset + 13];
      const uint16_t targetId = beLoad16(data + offset + 15);
      const uint32_t writeValue = beLoad32(data + offset + 17);

      EventVerdict verdict;
      verdict.recordIndex = record;
      verdict.eventClass = static_cast<EventClass>(eventClass);

      if (eventClass == static_cast<uint8_t>(EventClass::Memory)) {
        const AccessResult accessResult =
            checkAccess(address, size == 0 ? 1 : size, access, mode, asid);
        verdict.allowed = accessResult.allowed;
        verdict.fault = accessResult.fault;
        verdict.detail = accessResult.detail;
      } else if (eventClass == static_cast<uint8_t>(EventClass::HmSlave)) {
        const HmatrixResult hm = checkSlaveAccess(
            static_cast<uint8_t>(targetId & 0xFFu), masterId, mode, access);
        verdict.allowed = hm.allowed;
        verdict.fault = hm.fault;
        verdict.detail = hm.detail;
      } else if (eventClass ==
                 static_cast<uint8_t>(EventClass::HmConfig)) {
        HmReg reg;
        uint8_t index;
        if (!hmRegisterId(targetId, reg, index)) {
          verdict.fault = FaultCode::HmBadRegister;
          verdict.detail = "事件目标寄存器 ID 无法识别：" +
                            std::to_string(targetId);
        } else if (access == AccessType::Write) {
          const HmatrixResult hm =
              checkConfigWrite(reg, index, masterId, mode, writeValue);
          verdict.allowed = hm.allowed;
          verdict.fault = hm.fault;
          verdict.detail = hm.detail;
        } else {
          verdict.allowed = true;
          verdict.fault = FaultCode::None;
        }
      } else {
        report.ok = false;
        report.addDiagnostic(Diagnostic::Error, 0,
                             "事件记录 " + std::to_string(record) +
                                 " 未知 event_class=" +
                                 std::to_string(eventClass));
        return report;
      }
      report.events.push_back(verdict);
      ++report.records;
      offset += 21;
    } else {
      report.ok = false;
      report.addDiagnostic(Diagnostic::Error, 0,
                            "记录 " + std::to_string(record) +
                                " 未知 kind=" + std::to_string(kind));
      return report;
    }
  }

  collectImageDiagnostics(report);
  return report;
}

void Engine::collectImageDiagnostics(LoadReport &report) const {
  // 映像级静态核验：对齐诊断（Error）+ 多命中冲突诊断（Warning）。
  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    const TlbEntry &entry = tlb_[i];
    if (!entry.valid) {
      continue;
    }
    if (!entry.alignmentValid) {
      report.addDiagnostic(
          Diagnostic::Error, tlbehiRegister(i),
          "TLB[" + std::to_string(i) + "] " + pageSizeName(entry.size) +
              " 条目自然对齐失败（VPN对齐=" +
              (entry.vpnAligned ? "是" : "否") +
              " PFN对齐=" + (entry.pfnAligned ? "是" : "否") + "）");
    }
  }
  for (const TlbConflictPair &pair : analyzeTlbConflicts()) {
    report.addDiagnostic(Diagnostic::Warning, tlbehiRegister(pair.first),
                         pair.reason);
  }
}

LoadReport Engine::loadRawRegisterImage(const std::vector<uint8_t> &bytes) {
  return loadRawRegisterImage(bytes.data(), bytes.size());
}

LoadReport Engine::loadRawRegisterImage(const uint8_t *data,
                                        std::size_t length) {
  LoadReport report;
  if (data == nullptr || length < RAW_IMAGE_SIZE) {
    report.ok = false;
    report.addDiagnostic(Diagnostic::Error, REG_MMUCR,
                         "裸寄存器映像长度不足：需要 " +
                             std::to_string(RAW_IMAGE_SIZE) + " 字节，实际 " +
                             std::to_string(length) + " 字节");
    return report;
  }

  std::size_t offset = 0;
  applyRegister(REG_MMUCR, beLoad32(data + offset));
  offset += 4;
  ++report.records;

  for (std::size_t i = 0; i < TLB_ENTRIES; ++i) {
    const uint32_t hi = beLoad32(data + offset);
    const uint32_t lo = beLoad32(data + offset + 4);
    offset += 8;
    applyRegister(tlbehiRegister(i), hi);
    applyRegister(tlbeloRegister(i), lo);
    report.records += 2;
  }
  for (std::size_t m = 0; m < HM_MASTERS; ++m) {
    applyRegister(mcfgRegister(m), beLoad32(data + offset));
    offset += 4;
    ++report.records;
  }
  for (std::size_t s = 0; s < HM_SLAVES; ++s) {
    applyRegister(scfgRegister(s), beLoad32(data + offset));
    offset += 4;
    ++report.records;
  }
  for (std::size_t s = 0; s < HM_SLAVES; ++s) {
    applyRegister(prasRegister(s), beLoad32(data + offset));
    offset += 4;
    ++report.records;
  }
  applyRegister(REG_SFR_LOCK, beLoad32(data + offset));
  offset += 4;
  ++report.records;
  for (std::size_t s = 0; s < HM_SLAVES; ++s) {
    applyRegister(sfrRouteRegister(s), beLoad32(data + offset));
    offset += 4;
    ++report.records;
  }

  collectImageDiagnostics(report);
  return report;
}

} // namespace avr32sec
