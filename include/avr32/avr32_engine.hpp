// SPDX-License-Identifier: MIT
//
// avr32_engine.hpp - AVR32 (AT32AP7000) 变长页 MMU + HMATRIX 防护验证引擎
//
// 零第三方依赖的 C++17 隔离引擎，供工业嵌入式实时内核安全验证宿主嵌入调用。
// 本头文件是引擎的唯一公共 C++ 接口；实现见 src/avr32_engine.cpp。
//
// 寄存器位编码与 Linux AVR32 内核 arch/avr32/include/asm/sysreg.h 的位域
// 定义保持一致：
//   MMUCR : E@0 M@1 I@2 N@3 S@4（S=分段模式）
//   TLBEHI: ASID[7:0] I@8 V@9 VPN[31:10]
//   TLBELO: W@0 D@1 SZ[3:2] AP[6:4] B@7 G@8 C@9 PFN[31:10]
//   SZ    : 0=1KiB 1=4KiB 2=64KiB 3=1MiB

#ifndef AVR32_SEC_ENGINE_HPP
#define AVR32_SEC_ENGINE_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace avr32sec {

constexpr std::size_t TLB_ENTRIES = 32;
constexpr std::size_t HM_MASTERS = 16;
constexpr std::size_t HM_SLAVES = 16;
constexpr std::size_t NO_ENTRY = static_cast<std::size_t>(-1);

// ---------------------------------------------------------------------------
// 寄存器位掩码（大端字节流解析后按主机序 uint32 处理）
// ---------------------------------------------------------------------------
constexpr uint32_t MMUCR_E = 1u << 0; // MMU 使能
constexpr uint32_t MMUCR_M = 1u << 1; // 共享模式（TLB/ASID 共享语义）
constexpr uint32_t MMUCR_I = 1u << 2; // MMUCR.I（架构保留控制位，原样解码）
constexpr uint32_t MMUCR_N = 1u << 3; // MMUCR.N（架构保留控制位，原样解码）
constexpr uint32_t MMUCR_S = 1u << 4; // 分段模式使能

constexpr uint32_t TLBEHI_ASID_MASK = 0x000000FFu;
constexpr uint32_t TLBEHI_I_BIT = 0x00000100u; // bit8：指令侧标记位
constexpr uint32_t TLBEHI_V_BIT = 0x00000200u; // bit9：有效位
constexpr uint32_t TLBEHI_VPN_MASK = 0xFFFFFC00u; // VPN[31:10]

constexpr uint32_t TLBELO_W_BIT = 1u << 0;
constexpr uint32_t TLBELO_D_BIT = 1u << 1;
constexpr uint32_t TLBELO_SZ_SHIFT = 2;
constexpr uint32_t TLBELO_SZ_MASK = 0x3u << 2;
constexpr uint32_t TLBELO_AP_SHIFT = 4;
constexpr uint32_t TLBELO_AP_MASK = 0x7u << 4;
constexpr uint32_t TLBELO_B_BIT = 1u << 7;
constexpr uint32_t TLBELO_G_BIT = 1u << 8; // 全局位：跨 ASID 匹配
constexpr uint32_t TLBELO_C_BIT = 1u << 9;
constexpr uint32_t TLBELO_PFN_MASK = 0xFFFFFC00u; // PFN[31:10]

// ---------------------------------------------------------------------------
// 大端寄存器字节流容器格式（v1）
//
//   偏移  长度  字段
//   0     4     魔数 "AV32" (0x41 0x56 0x33 0x32)
//   4     2     版本号 = 1（大端 u16）
//   6     2     保留标志 = 0
//   8     4     记录数 N（大端 u32）
//   12    ...   N 条定长记录：
//
//   记录 kind=1（寄存器映像记录，总长 7 字节）：
//     +0    u8   kind = 1
//     +1..2 u16  reg_id（大端）
//     +3..6 u32  value（大端）
//
//   记录 kind=2（验证事件记录，总长 21 字节）：
//     +0    u8   kind = 2
//     +1    u8   event_class: 0=内存访存 1=HMATRIX 从机数据访问 2=HMATRIX 配置写
//     +2    u8   privilege: 0=Application 1=Supervisor
//     +3    u8   access: 0=Read 1=Write 2=Execute
//     +4    u8   保留 = 0
//     +5..6 u16  master_id（大端）
//     +7..10 u32 address（大端；内存事件为虚拟地址，HM 事件为总线地址）
//     +11..12 u16 size（大端；访存宽度字节数）
//     +13   u8   asid（内存事件使用）
//     +14   u8   保留 = 0
//     +15..16 u16 target_id（HM 从机号；HM 配置事件为 reg_id）
//     +17..20 u32 write_value（HM 配置写事件的值）
// ---------------------------------------------------------------------------
constexpr char STREAM_MAGIC[4] = {'A', 'V', '3', '2'};
constexpr uint16_t STREAM_VERSION = 1;

enum class StreamKind : uint8_t { Register = 1, Event = 2 };
enum class EventClass : uint8_t { Memory = 0, HmSlave = 1, HmConfig = 2 };

// 寄存器记录使用的 reg_id 编码（u16）。
enum RegisterId : uint16_t {
  REG_MMUCR = 0x0000,
  REG_TLBEHI_BASE = 0x0100, // + TLB 索引 0..31
  REG_TLBELO_BASE = 0x0200,
  REG_MCFG_BASE = 0x0300, // + 主控号 0..15
  REG_SCFG_BASE = 0x0400, // + 从机号 0..15
  REG_PRAS_BASE = 0x0500, // + 从机号 0..15
  REG_SFR_LOCK = 0x0600, // 受保护 SFR 锁位掩码（bit s 锁定从机/路由 s）
  REG_SFR_ROUTE_BASE = 0x0700, // + 从机号 0..15（SFR 路由/默认主控）
};

inline uint16_t tlbehiRegister(std::size_t index) {
  return static_cast<uint16_t>(REG_TLBEHI_BASE + (index & 0x1Fu));
}
inline uint16_t tlbeloRegister(std::size_t index) {
  return static_cast<uint16_t>(REG_TLBELO_BASE + (index & 0x1Fu));
}
inline uint16_t mcfgRegister(std::size_t master) {
  return static_cast<uint16_t>(REG_MCFG_BASE + (master & 0x0Fu));
}
inline uint16_t scfgRegister(std::size_t slave) {
  return static_cast<uint16_t>(REG_SCFG_BASE + (slave & 0x0Fu));
}
inline uint16_t prasRegister(std::size_t slave) {
  return static_cast<uint16_t>(REG_PRAS_BASE + (slave & 0x0Fu));
}
inline uint16_t sfrRouteRegister(std::size_t slave) {
  return static_cast<uint16_t>(REG_SFR_ROUTE_BASE + (slave & 0x0Fu));
}

// HMATRIX SCFG 字中本引擎使用的安全属性位（线路编码，文档化约定）。
constexpr uint32_t SCFG_SLOT_CYCLE_MASK = 0x000000FFu; // [7:0] 仲裁时隙
constexpr uint32_t SCFG_DEFMSTR_TYPE_SHIFT = 16;
constexpr uint32_t SCFG_DEFMSTR_TYPE_MASK = 0x3u << 16; // [17:16]
constexpr uint32_t SCFG_FIXED_DEFMSTR_SHIFT = 18;
constexpr uint32_t SCFG_FIXED_DEFMSTR_MASK = 0x3Fu << 18; // [23:18] 路由主控
constexpr uint32_t SCFG_WRITE_PROTECT = 1u << 24; // 只读从机（拒绝写）
constexpr uint32_t SCFG_PRIV_REQUIRED = 1u << 25; // 仅 Supervisor 可访问

// ---------------------------------------------------------------------------
// 基础枚举与工具
// ---------------------------------------------------------------------------
enum class PrivMode : uint8_t { Application = 0, Supervisor = 1 };

enum class AccessType : uint8_t { Read = 0, Write = 1, Execute = 2 };

// SZ[1:0] 到页长的编码（与 AVR32 架构一致）。
enum class PageSize : uint8_t { KiB1 = 0, KiB4 = 1, KiB64 = 2, MiB1 = 3 };

uint32_t pageBytes(PageSize size);
PageSize pageSizeFromCode(uint8_t code);
const char *pageSizeName(PageSize size);
const char *privModeName(PrivMode mode);
const char *accessTypeName(AccessType access);

// 故障码：引擎所有拒绝路径均返回明确、可断言的故障类别。
enum class FaultCode : uint16_t {
  None = 0,
  // 字节流解析
  StreamBadMagic,
  StreamBadVersion,
  StreamTruncated,
  StreamBadRecord,
  // MMU / TLB
  TlbAlignment, // VPN/PFN 未按页长自然对齐
  TlbMiss, // 无匹配有效表项
  TlbMultiHit, // 同地址/ASID 多命中冲突（含混合页长与 G=1）
  PermissionDenied, // AP × 特权模式 × 读写执行 裁决拒绝
  SegmentPrivilege, // 分段模式下 Application 访问 P1..P4 特权直映段
  AddressWrap, // 访存区间在 32 位地址空间回绕
  BadAccessSize,
  // HMATRIX
  HmUnprivilegedConfig, // 非特权主控写 HMATRIX/SFR 配置
  HmRouteLocked, // 写已被 SFR 锁位锁定的从机路由/配置
  HmReadOnlyWrite, // 写只读从机
  HmSlavePrivilege, // 从机要求 Supervisor 而主控为 Application
  HmUnknownTarget,
  HmBadRegister,
};

const char *faultName(FaultCode code);

struct PermissionBits {
  bool read = false;
  bool write = false;
  bool execute = false;
};

// 3 位 AP 编码 × 特权模式的读写执行矩阵（AVR32 MMU 裁决表的引擎重建）。
//
//  AP    Supervisor          Application
//  000   无                  无
//  001   R/W                 无（内核数据页）
//  010   R/W                 R（用户只读）
//  011   R/W                 R/W（用户数据页）
//  100   R/X                 无（内核代码页）
//  101   R/X                 R/X（用户代码页）
//  110   R                   R（共享只读）
//  111   R/W/X               R/W/X（全访问）
PermissionBits apPermissions(uint8_t apCode, PrivMode mode);
bool apAllows(uint8_t apCode, PrivMode mode, AccessType access);

// ---------------------------------------------------------------------------
// 解码后的寄存器状态
// ---------------------------------------------------------------------------
struct MmuControl {
  uint32_t raw = 0;
  bool enable = false; // E
  bool shared = false; // M 共享模式
  bool mmuI = false; // MMUCR.I
  bool mmuN = false; // MMUCR.N
  bool segment = false; // S
};

struct TlbEntry {
  uint32_t hi = 0;
  uint32_t lo = 0;

  bool valid = false; // TLBEHI.V
  bool instructionTag = false; // TLBEHI.I
  uint8_t asid = 0; // TLBEHI.ASID[7:0]
  uint32_t vpnField = 0; // TLBEHI.VPN[31:10] 原值
  uint32_t vaBase = 0; // 页虚拟基址（= vpnField，对齐校验后即页基）

  uint32_t pfnField = 0; // TLBELO.PFN[31:10] 原值
  uint32_t paBase = 0; // 页物理基址

  bool cacheable = false; // C
  bool global = false; // G
  bool bufferable = false; // B
  uint8_t ap = 0; // AP[2:0]
  PageSize size = PageSize::KiB1; // SZ[1:0]
  bool dirty = false; // D
  bool writable = false; // W

  bool vpnAligned = true;
  bool pfnAligned = true;
  bool alignmentValid = true; // vpnAligned && pfnAligned
  uint32_t alignmentMask = 0; // 该页长要求清零的 VPN/PFN 位掩码
};

struct MasterConfig {
  uint32_t raw = 0;
  uint8_t ulbt = 0; // MCFG[2:0] 突发长度类型
};

struct SlaveConfig {
  uint32_t raw = 0;
  uint8_t slotCycle = 0; // SCFG[7:0]
  uint8_t defmstrType = 0; // SCFG[17:16]
  uint8_t fixedDefmstr = 0; // SCFG[23:18] 固定路由主控
  bool writeProtect = false; // SCFG.24 只读
  bool privRequired = false; // SCFG.25 特权必需
};

struct SlavePriority {
  uint32_t raw = 0;
  std::array<uint8_t, 8> priority{}; // PRAS 中 8 个主控的 4 位优先级
};

struct HmatrixState {
  std::array<MasterConfig, HM_MASTERS> mcfg{};
  std::array<SlaveConfig, HM_SLAVES> scfg{};
  std::array<SlavePriority, HM_SLAVES> pras{};
  std::array<uint32_t, HM_SLAVES> sfrRoute{};
  uint32_t sfrLockMask = 0; // SFR_LOCK：bit s 锁定从机 s 的路由/配置
};

// ---------------------------------------------------------------------------
// 裁决结果
// ---------------------------------------------------------------------------
struct ChunkResult {
  uint32_t va = 0;
  uint32_t pa = 0;
  uint32_t bytes = 0;
  bool ok = false;
  FaultCode fault = FaultCode::None;
  std::size_t entryIndex = NO_ENTRY;
};

struct TranslationResult {
  bool allowed = false;
  FaultCode fault = FaultCode::None;
  std::string detail;

  uint32_t va = 0;
  uint32_t pa = 0;
  std::size_t entryIndex = NO_ENTRY;
  TlbEntry entry{};
  PermissionBits permissions{};
  bool segmentDirect = false; // 命中 P1..P4 特权直映段（恒等映射）
  bool mmuBypass = false; // MMUCR.E=0，TLB 旁路（恒等映射）

  // 多命中时全部匹配表项索引；单命中时长度为 1。
  std::vector<std::size_t> candidates;
};

struct AccessResult {
  bool allowed = false;
  FaultCode fault = FaultCode::None;
  std::string detail;

  uint32_t va = 0;
  uint16_t size = 0;
  bool wrapped = false; // 32 位地址回绕
  bool unaligned = false; // 访问宽度自然未对齐（仅标记）
  bool crossedBoundary = false; // 跨越 4KiB 页边界
  uint32_t firstPhysical = 0;

  std::vector<ChunkResult> chunks; // 拆段/拆页后的逐块核验结果
  std::vector<std::size_t> multiHitIndices;
};

struct HmatrixResult {
  bool allowed = false;
  FaultCode fault = FaultCode::None;
  std::string detail;
  uint16_t masterId = 0;
  uint8_t slaveId = 0;
};

struct Diagnostic {
  enum Severity { Info, Warning, Error } severity = Warning;
  uint16_t regId = 0;
  std::string message;
};

struct EventVerdict {
  std::size_t recordIndex = 0;
  EventClass eventClass = EventClass::Memory;
  bool allowed = false;
  FaultCode fault = FaultCode::None;
  std::string detail;
};

struct LoadReport {
  bool ok = true; // 容器级解析是否成功（记录级诊断见 diagnostics）
  std::size_t records = 0;
  std::vector<Diagnostic> diagnostics;
  std::vector<EventVerdict> events;

  void addDiagnostic(Diagnostic::Severity severity, uint16_t regId,
                     const std::string &message);
  bool hasError() const;
};

enum class HmReg : uint8_t { Mcfg = 0, Scfg = 1, Pras = 2, SfrLock = 3, SfrRoute = 4 };

// 统一总线事务描述（宿主也可直接构造后调用 checkTransaction）。
struct BusTransaction {
  uint16_t masterId = 0;
  PrivMode mode = PrivMode::Application;
  AccessType access = AccessType::Read;

  bool config = false; // true=HMATRIX 配置寄存器访问；false=从机数据访问
  HmReg reg = HmReg::Scfg;
  uint8_t index = 0; // 配置寄存器索引（主控/从机号；SfrLock 忽略）
  uint8_t slaveId = 0; // 数据访问目标从机
  uint32_t address = 0; // 总线地址（报告用）
  uint32_t value = 0; // 配置写值
};

struct TlbWriteCheck {
  bool alignmentOk = true;
  FaultCode alignmentFault = FaultCode::None;
  std::string alignmentDetail;
  std::vector<std::size_t> conflictIndices; // 与候选条目键域相交的既有表项
};

struct TlbConflictPair {
  std::size_t first = 0;
  std::size_t second = 0;
  uint8_t asid = 0;
  std::string reason;
};

// ---------------------------------------------------------------------------
// 大端编解码与字节流构造器（宿主生成验证向量用）
// ---------------------------------------------------------------------------
uint16_t beLoad16(const uint8_t *p);
uint32_t beLoad32(const uint8_t *p);
void beStore16(uint8_t *p, uint16_t value);
void beStore32(uint8_t *p, uint32_t value);

class StreamWriter {
public:
  StreamWriter();

  void addRegister(uint16_t regId, uint32_t value);
  void addMemoryEvent(PrivMode mode, AccessType access, uint16_t masterId,
                      uint32_t address, uint16_t size, uint8_t asid);
  void addHmSlaveEvent(uint16_t masterId, PrivMode mode, AccessType access,
                       uint8_t slaveId, uint32_t address);
  void addHmConfigEvent(uint16_t masterId, PrivMode mode, uint16_t regId,
                         uint32_t value);

  std::vector<uint8_t> finish() const;
  std::size_t recordCount() const { return recordCount_; }

private:
  void appendRecord(const uint8_t *bytes, std::size_t length);
  std::vector<uint8_t> records_;
  std::size_t recordCount_ = 0;
};

// ---------------------------------------------------------------------------
// 隔离验证引擎
// ---------------------------------------------------------------------------
class Engine {
public:
  Engine();

  // 从大端原始寄存器字节流加载映像并重放其中的事件记录。
  LoadReport loadStream(const uint8_t *data, std::size_t length);
  LoadReport loadStream(const std::vector<uint8_t> &bytes);

  // 固定布局的大端裸寄存器映像（无容器封装，共 520 字节）：
  //   [0..3]    MMUCR u32
  //   [4..259]  32 × (TLBEHI u32, TLBELO u32)
  //   [260..323] 16 × MCFG u32
  //   [324..387] 16 × SCFG u32
  //   [388..451] 16 × PRAS u32
  //   [452..455] SFR_LOCK u32
  //   [456..519] 16 × SFR_ROUTE u32
  // 解析后同样执行对齐与多命中静态诊断。
  static constexpr std::size_t RAW_IMAGE_SIZE =
      4 + TLB_ENTRIES * 8 + HM_MASTERS * 4 + HM_SLAVES * 4 * 2 + 4 +
      HM_SLAVES * 4;
  LoadReport loadRawRegisterImage(const uint8_t *data, std::size_t length);
  LoadReport loadRawRegisterImage(const std::vector<uint8_t> &bytes);

  // 低层寄存器写入口（解析器与宿主共用），按 reg_id 解码并更新状态。
  void applyRegister(uint16_t regId, uint32_t value);
  uint32_t readRegister(uint16_t regId) const;

  const MmuControl &mmu() const { return mmu_; }
  const std::array<TlbEntry, TLB_ENTRIES> &tlb() const { return tlb_; }
  const HmatrixState &hmatrix() const { return hm_; }

  void setCurrentAsid(uint8_t asid) { currentAsid_ = asid; }
  uint8_t currentAsid() const { return currentAsid_; }

  // 分段保护掩码：bit k 对应段 Pk（k=0..7）。默认 0x1E = P1|P2|P3|P4，
  // 即任务要求的 P1–P4 特权物理直映段；宿主可扩展到全部 P0–P7。
  void setProtectedSegmentMask(uint8_t mask) { protectedSegmentMask_ = mask; }
  uint8_t protectedSegmentMask() const { return protectedSegmentMask_; }

  // 可信固件/引导路径置位 SFR 锁（粘滞）。
  void lockSlave(uint8_t slaveId);

  // -- MMU 地址转换与权限裁决（单地址）------------------------------------
  TranslationResult translate(uint32_t virtualAddress, AccessType access,
                              PrivMode mode, uint8_t asid) const;
  TranslationResult translate(uint32_t virtualAddress, AccessType access,
                              PrivMode mode) const {
    return translate(virtualAddress, access, mode, currentAsid_);
  }

  // -- 访存路径：回绕检查 + 跨 1KiB/页/段拆块逐块核验 ----------------------
  AccessResult checkAccess(uint32_t virtualAddress, uint16_t sizeBytes,
                            AccessType access, PrivMode mode, uint8_t asid);
  AccessResult checkAccess(uint32_t virtualAddress, uint16_t sizeBytes,
                            AccessType access, PrivMode mode) {
    return checkAccess(virtualAddress, sizeBytes, access, mode, currentAsid_);
  }

  // 返回某虚拟地址在给定 ASID 下的全部匹配有效表项（含 G/M 共享规则）。
  std::vector<std::size_t> matchesAt(uint32_t virtualAddress,
                                     uint8_t asid) const;

  // -- 写表路径：对齐严格校验 + 与既有表项的多命中冲突检测 ------------------
  TlbWriteCheck checkTlbWrite(std::size_t index, uint32_t tlbehi,
                              uint32_t tlbelo) const;
  TlbWriteCheck installTlbEntry(std::size_t index, uint32_t tlbehi,
                                uint32_t tlbelo);

  // 全表两两冲突分析（地址区间相交且 ASID 域相交）。
  std::vector<TlbConflictPair> analyzeTlbConflicts() const;

  // -- HMATRIX 总线矩阵防护 ------------------------------------------------
  HmatrixResult checkSlaveAccess(uint8_t slaveId, uint16_t masterId,
                                 PrivMode mode, AccessType access) const;
  HmatrixResult checkConfigWrite(HmReg reg, uint8_t index, uint16_t masterId,
                                 PrivMode mode, uint32_t value) const;
  // 校验通过后真正提交配置寄存器写（锁状态粘滞）。
  HmatrixResult commitConfigWrite(HmReg reg, uint8_t index, uint16_t masterId,
                                  PrivMode mode, uint32_t value);
  HmatrixResult checkTransaction(const BusTransaction &transaction) const;

  // -- 段映射 --------------------------------------------------------------
  // 返回段索引：0..7 = P0..P7（每段 256MiB），8=U0(512MiB)，9=U1(512MiB)，
  // 10=U2(1GiB)。
  static int segmentOf(uint32_t address);
  static const char *segmentName(int segmentIndex);
  static uint32_t segmentBase(int segmentIndex);
  static uint32_t segmentSize(int segmentIndex);

  // 解码一对 TLB 寄存器（供宿主/测试直接使用）。
  static TlbEntry decodeTlbEntry(uint32_t tlbehi, uint32_t tlbelo);
  static bool hmRegisterId(uint16_t regId, HmReg &reg, uint8_t &index);

private:
  MmuControl mmu_{};
  std::array<TlbEntry, TLB_ENTRIES> tlb_{};
  std::array<uint32_t, TLB_ENTRIES> rawHi_{};
  std::array<uint32_t, TLB_ENTRIES> rawLo_{};
  HmatrixState hm_{};
  uint8_t currentAsid_ = 0;
  uint8_t protectedSegmentMask_ = 0x1E; // P1|P2|P3|P4

  void decodeMmucr(uint32_t value);
  void decodeScfg(uint8_t slave, uint32_t value);
  void decodePras(uint8_t slave, uint32_t value);
  void collectImageDiagnostics(LoadReport &report) const;
};

} // namespace avr32sec

#endif // AVR32_SEC_ENGINE_HPP
