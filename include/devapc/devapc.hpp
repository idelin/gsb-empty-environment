// SPDX-License-Identifier: MIT
//
// devapc.hpp — MediaTek DevAPC (Device Access Permission Controller)
// 多域外设访问控制矩阵的宿主建模库。
//
// 纯 C++17、仅依赖标准库、无第三方依赖；所有类型位于 namespace devapc，
// 可作为静态库接入，也可直接将本头文件与 src/devapc.cpp 加入工程。
//
// 模型覆盖：
//   * 16 个总线安全域 DOM_ID(0..15) 与主控域分配表 MAS_DOM / MAS_SEC_ATTR；
//   * 从属外设二维权限表 [DOM_ID][slave]，2-bit 编码四档权限并紧密打包
//     进 32 位 APC 寄存器（每寄存器 16 个 2-bit 字段）；
//   * 一次性不可逆锁 DOM_LOCK / APC_LOCK（仅 systemReset() 可解除）；
//   * 违例状态/调试寄存器 VIO_STA / VIO_DBG 与主机侧审计日志；
//   * 配置写入校验：保留位、地址窗口重叠、64 位回绕；
//   * 总线事务仲裁：真实绑定域/安全态查表、伪造 DOM_ID 识别、
//     跨从属窗口边界突发整笔阻断、首次违例地址与主控标识精确记录。

#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace devapc {

// ---------------------------------------------------------------------------
// 规模常量（与 DevAPC 寄存器组织对应）
// ---------------------------------------------------------------------------

constexpr uint32_t DOMAIN_COUNT = 16;  // DOM_ID 0..15
constexpr uint32_t MASTER_COUNT = 16;  // MAS 主控条目数（MAS_DOM_0/1）
constexpr uint32_t SLAVE_CAPACITY = 64; // 从属槽位上限（4 个 APC 组/域）
constexpr uint32_t SLAVES_PER_APC_REG = 16; // 每个 32 位 APC 寄存器打包 16 个 2-bit 字段
constexpr uint32_t APC_GROUPS_PER_DOMAIN = SLAVE_CAPACITY / SLAVES_PER_APC_REG; // 4
constexpr uint32_t APC_REGISTER_COUNT = DOMAIN_COUNT * APC_GROUPS_PER_DOMAIN; // 64

// DOM_ID 角色约定（0..15 对应 AP / TEE / 基带 / 协处理器 / DMA 等主控域）
constexpr uint8_t DOM_ID_AP = 0;    // AP 应用处理器域
constexpr uint8_t DOM_ID_TEE = 1;   // TEE / 安全 OS 域
constexpr uint8_t DOM_ID_MODEM = 2; // 基带 (Modem) 域
constexpr uint8_t DOM_ID_CP = 3;    // 协处理器 (Co-Processor) 域
constexpr uint8_t DOM_ID_DMA = 4;   // DMA 主控域
// DOM_ID 5..15 保留给扩展协处理器 / DMA 主控。

// 示例主控标识（MAS 表索引，可按集成方拓扑自行使用 0..15）
constexpr uint32_t MAS_ID_AP_NS = 0;  // AP 普通世界主控
constexpr uint32_t MAS_ID_AP_SEC = 1; // AP 安全世界主控
constexpr uint32_t MAS_ID_TEE = 2;    // TEE 主控
constexpr uint32_t MAS_ID_MODEM = 3;  // 基带主控
constexpr uint32_t MAS_ID_CP = 4;     // 协处理器主控
constexpr uint32_t MAS_ID_DMA = 5;    // 外设 DMA 主控

constexpr uint32_t K_NO_WINDOW = 0xFFFFFFFFu;
constexpr uint32_t K_AUTO_SLAVE_INDEX = 0xFFFFFFFFu;

// ---------------------------------------------------------------------------
// APC 2-bit 权限编码（紧密打包进 APC 寄存器的字段值）
// ---------------------------------------------------------------------------

enum ApcPermission : uint8_t {
    NO_PROTECTION = 0, // 0b00：无保护，安全/非安全的读、写均放行
    SEC_RW_ONLY = 1,   // 0b01：仅安全侧可读写，非安全 R/W 均拦截
    SEC_RW_NS_R = 2,   // 0b10：安全侧 R/W；非安全仅可读，非安全写拦截
    FORBIDDEN = 3      // 0b11：任何域、任何安全态、任何方向均禁止
};

// ---------------------------------------------------------------------------
// MMIO 寄存器映射（宿主模型中的寄存器偏移）
// ---------------------------------------------------------------------------

enum DevApcRegisterOffset : uint32_t {
    REG_DOM_LOCK = 0x000,         // 域分配锁：bit0=DOM_LOCK（写 1 永久置位）
    REG_APC_LOCK = 0x004,         // 权限锁：bit0=APC_LOCK（写 1 永久置位）
    REG_VIO_STA = 0x008,          // 违例状态（粘性，W1C）
    REG_VIO_DBG_INFO = 0x00C,     // 首次违例调试信息（原因/声明域/窗口/权限）
    REG_VIO_DBG_ADDR_LO = 0x010,  // 首次违例地址低 32 位
    REG_VIO_DBG_ADDR_HI = 0x014,  // 首次违例地址高 32 位
    REG_VIO_DBG_MASTER = 0x018,   // 首次违例主控标识与真实绑定域/安全态
    REG_MAS_SEC_ATTR = 0x020,     // 主控安全属性：bit i = master i 为安全主控
    REG_MAS_DOM_0 = 0x030,        // master 0..7 的 4-bit DOM_ID（每 nibble 一个）
    REG_MAS_DOM_1 = 0x034,        // master 8..15 的 4-bit DOM_ID
    REG_APC_BASE = 0x100          // APC 寄存器组基址：
                                  //   offset = REG_APC_BASE + 4*(dom*4 + group)
};
constexpr uint32_t REG_APC_END = REG_APC_BASE + 4u * APC_REGISTER_COUNT; // 0x200

// REG_VIO_STA 位域
constexpr uint32_t VIO_STA_PENDING = 1u << 0;       // 存在未清除违例
constexpr uint32_t VIO_STA_PERM_DENIED = 1u << 1;   // 矩阵权限拒绝
constexpr uint32_t VIO_STA_BOUNDARY = 1u << 2;      // 跨从属窗口边界突发
constexpr uint32_t VIO_STA_FORGED = 1u << 3;        // 伪造 DOM_ID/安全态
constexpr uint32_t VIO_STA_UNMAPPED = 1u << 4;      // 地址未落入任何窗口
constexpr uint32_t VIO_STA_ADDRESS_WRAP = 1u << 5;  // 事务地址 64 位回绕
constexpr uint32_t VIO_STA_REASON_SHIFT = 8;
constexpr uint32_t VIO_STA_REASON_MASK = 0x00000F00u;
constexpr uint32_t VIO_STA_COUNT_SHIFT = 16;
constexpr uint32_t VIO_STA_COUNT_MASK = 0xFFFF0000u;
constexpr uint32_t VIO_STA_WRITE_MASK = 0x0000003Fu; // 低 6 位为 W1C 状态位

constexpr uint32_t LOCK_BIT = 1u << 0;
constexpr uint32_t MAS_SEC_ATTR_VALID_MASK = 0x0000FFFFu; // 仅 16 个主控位有效

// 配置写入方安全侧（用于显式建模“安全侧 / 非安全侧”均受锁约束）
enum class CallerSecurity : uint8_t {
    SecureSide,
    NonSecureSide
};

// 配置/寄存器写入返回码（不使用异常，便于固件与嵌入式接入）
enum class ConfigStatus : uint8_t {
    Ok = 0,
    ReservedBits,      // 写入了寄存器保留位
    UnknownRegister,   // 访问了未实现的寄存器偏移
    ReadOnlyRegister,  // 对只读调试寄存器执行写
    Locked,            // 对应锁已置位，改写被永久阻断
    InvalidMaster,      // 主控标识越界（>= MASTER_COUNT）
    InvalidDomain,      // DOM_ID 越界（>= DOMAIN_COUNT）
    InvalidSlave,       // 从属槽位越界（>= SLAVE_CAPACITY）
    InvalidArgument,    // 组号等参数非法
    SlaveIndexInUse,   // 显式指定的从属槽位已被占用
    TooManySlaves,      // 从属窗口数超过 SLAVE_CAPACITY
    WindowZeroSize,     // 窗口长度为 0
    WindowWrap,         // base + size 发生 64 位回绕
    WindowOverlap,      // 与既有地址窗口重叠
    InvalidLength       // 事务突发长度为 0
};

const char* configStatusName(ConfigStatus status) noexcept;

// 仲裁拒绝原因（同时编码进 VIO_STA reason 字段与审计记录）
enum class ViolationReason : uint8_t {
    None = 0,
    ForgedDomId = 1,          // 事务呈现的 DOM_ID/安全态与主控真实绑定不符
    UnknownMaster = 2,        // 主控标识超出分配表
    InvalidTransaction = 3,   // 非法事务（如长度 0）
    AddressWrap = 4,           // 事务区间 [addr, addr+len) 64 位回绕
    UnmappedAddress = 5,       // 起始地址不属于任何已配置从属窗口
    CrossWindowBoundary = 6,   // 突发区间跨越所属从属窗口边界（整笔阻断）
    PermissionDenied = 7      // 二维权限表裁决拒绝
};

const char* violationReasonName(ViolationReason reason) noexcept;

// 主控在 MAS 表中的真实绑定
struct MasterBinding {
    uint8_t dom = DOM_ID_AP;  // MAS_DOM：真实 DOM_ID
    bool secure = false;       // MAS_SEC_ATTR：真实安全态
};

// 一个从属外设地址窗口及其二维权限行 perm[DOM_ID]
struct SlaveWindow {
    uint32_t slave_index = 0;                      // APC 从属槽位（打包字段索引）
    std::string name;                              // 外设名（审计可读）
    uint64_t base = 0;                             // 窗口基址（含）
    uint64_t size = 0;                             // 窗口字节长度（>0）
    std::array<ApcPermission, DOMAIN_COUNT> perm{}; // 该外设对 16 个域的权限

    uint64_t end() const noexcept { return base + size; } // 排他上界（构造时保证不回绕）
};

// addSlaveWindow 的完整配置
struct SlaveWindowConfig {
    std::string name;
    uint64_t base = 0;
    uint64_t size = 0;
    uint32_t slave_index = K_AUTO_SLAVE_INDEX; // K_AUTO_SLAVE_INDEX 表示自动分配空槽
    std::array<ApcPermission, DOMAIN_COUNT> perm{};
};

// 一次总线事务。
// 仲裁始终以 master_id 在 MAS 表中的“真实绑定”为准；
// 若携带 has_presentation=true，则总线上呈现的 dom/secure 会与真实绑定
// 交叉校验，不一致即判定伪造 DOM_ID 越权。
struct BusTransaction {
    uint32_t master_id = 0;
    uint64_t address = 0;
    uint32_t length = 1; // 突发字节数（>=1）
    bool write = false;  // false=读，true=写

    uint8_t presented_dom = 0;
    bool presented_secure = false;
    bool has_presentation = false;

    // 真实硬件路径：DOM_ID/安全态由主控端口绑定驱动，无额外声明可校验
    static BusTransaction honest(uint32_t master_id, uint64_t address,
                                 uint32_t length, bool write) noexcept;

    // 伪造路径：显式给出事务总线上声称的域与安全态
    static BusTransaction spoofed(uint32_t master_id, uint8_t dom, bool secure,
                                  uint64_t address, uint32_t length,
                                  bool write) noexcept;
};

// 一条违例审计记录（VIO_DBG 的主机侧完整镜像 + 审计日志条目）
struct ViolationRecord {
    uint64_t sequence = 0;                 // 自系统复位起的单调序号
    ViolationReason reason = ViolationReason::None;
    uint64_t address = 0;                  // 首次违例地址（精确到首个坏字节）
    uint64_t length = 0;                    // 突发长度
    uint32_t master_id = 0;                 // 主控标识
    uint8_t bound_dom = 0;                  // 真实绑定 DOM_ID
    bool bound_secure = false;              // 真实绑定安全态
    uint8_t presented_dom = 0;              // 事务声称 DOM_ID
    bool presented_secure = false;
    bool has_presentation = false;
    bool is_write = false;
    uint32_t window_slave_index = K_NO_WINDOW;
    std::string window_name;
    ApcPermission permission = NO_PROTECTION; // 命中的矩阵编码
};

struct ArbitrationResult {
    bool allowed = false;
    ViolationReason reason = ViolationReason::None; // allowed=true 时为 None
    ViolationRecord violation;                       // 拒绝时的完整记录
};

// ---------------------------------------------------------------------------
// 纯函数：2-bit 编码裁决与紧密打包
// ---------------------------------------------------------------------------

// 依据权限编码、主控真实安全态与读写方向判定是否放行。
//   NO_PROTECTION  : 全部放行
//   SEC_RW_ONLY    : 仅安全侧放行（非安全 R/W 全拒）
//   SEC_RW_NS_R    : 安全 R/W；非安全仅读；非安全写拒绝
//   FORBIDDEN      : 全部拒绝
bool permissionAllows(ApcPermission perm, bool secure, bool write) noexcept;

// 将 16 个 2-bit 权限字段紧密打包为一个 32 位 APC 寄存器字
// （field i 位于 bits [2i+1:2i]）。
uint32_t packApcWord(
    const std::array<ApcPermission, SLAVES_PER_APC_REG>& fields) noexcept;

// packApcWord 的逆操作。
void unpackApcWord(uint32_t word,
                   std::array<ApcPermission, SLAVES_PER_APC_REG>& out) noexcept;

// ---------------------------------------------------------------------------
// DevAPC 引擎
// ---------------------------------------------------------------------------

class DevApcEngine {
public:
    DevApcEngine() = default;

    // 系统复位：清除 DOM_LOCK/APC_LOCK、VIO_STA/VIO_DBG 与审计日志，
    // 并把 MAS/APC/窗口配置恢复为上电默认（全 NO_PROTECTION、无窗口）。
    // 这是解除不可逆锁的唯一路径。
    void systemReset() noexcept;

    // ---- 锁 ----
    bool domLockLocked() const noexcept { return dom_lock_; }
    bool apcLockLocked() const noexcept { return apc_lock_; }
    ConfigStatus lockDom(CallerSecurity caller = CallerSecurity::SecureSide);
    ConfigStatus lockApc(CallerSecurity caller = CallerSecurity::SecureSide);

    // ---- 主控域分配表 MAS_DOM / MAS_SEC_ATTR ----
    ConfigStatus setMasterDomain(uint32_t master_id, uint8_t dom);
    ConfigStatus setMasterSecure(uint32_t master_id, bool secure);
    MasterBinding masterBinding(uint32_t master_id) const noexcept;

    // ---- 从属窗口与二维权限表 ----
    ConfigStatus addSlaveWindow(const SlaveWindowConfig& config);
    ConfigStatus addSlaveWindow(const std::string& name, uint64_t base,
                                uint64_t size,
                                ApcPermission default_perm = NO_PROTECTION);
    ConfigStatus setWindowRange(uint32_t slave_index, uint64_t base, uint64_t size);
    ConfigStatus setPermission(uint8_t dom, uint32_t slave_index,
                                ApcPermission perm);
    ApcPermission permission(uint8_t dom, uint32_t slave_index) const noexcept;

    // 读取/编程某域某组的 APC 寄存器字（group 0..3，每组 16 个从属槽位）
    uint32_t apcRegisterWord(uint8_t dom, uint8_t group) const noexcept;
    ConfigStatus writeApcRegister(uint8_t dom, uint8_t group, uint32_t word,
                                  CallerSecurity caller = CallerSecurity::SecureSide);

    // ---- MMIO 风格寄存器访问（保留位校验 / 锁门控 / W1C / 只读调试）----
    ConfigStatus writeRegister(uint32_t offset, uint32_t value,
                                CallerSecurity caller = CallerSecurity::SecureSide);
    uint32_t readRegister(uint32_t offset) const noexcept;

    // ---- 违例状态与审计 ----
    uint32_t vioSta() const noexcept { return vio_sta_; }
    uint64_t violationCount() const noexcept { return audit_.size(); }
    const ViolationRecord* firstViolation() const noexcept; // VIO_DBG 首次捕获
    const ViolationRecord* lastViolation() const noexcept;  // 最近一条审计记录
    const std::vector<ViolationRecord>& auditLog() const noexcept { return audit_; }
    // 写 VIO_STA(W1C) 的语义化入口：清粘性状态与首次捕获；审计日志保留。
    void clearVioStatus();

    // ---- 总线事务仲裁（拒绝时同步记录 VIO_STA/VIO_DBG/审计）----
    ArbitrationResult arbitrate(const BusTransaction& tx);
    ArbitrationResult arbitrateMaster(uint32_t master_id, uint64_t address,
                                      uint32_t length, bool write);

    const std::vector<SlaveWindow>& windows() const noexcept { return windows_; }

private:
    const SlaveWindow* findWindowAt(uint64_t address) const;
    SlaveWindow* findWindowByIndex(uint32_t slave_index);
    void appendViolation(const ViolationRecord& record);
    uint32_t packMasDomRegister(uint32_t register_index) const noexcept;
    static uint32_t packVioDbgInfo(const ViolationRecord& record) noexcept;
    static uint32_t packVioDbgMaster(const ViolationRecord& record) noexcept;

    bool dom_lock_ = false;
    bool apc_lock_ = false;

    std::array<MasterBinding, MASTER_COUNT> masters_{};
    // perm_[DOM_ID][slave_index]
    std::array<std::array<ApcPermission, SLAVE_CAPACITY>, DOMAIN_COUNT> perm_{};
    std::vector<SlaveWindow> windows_;

    uint32_t vio_sta_ = 0;
    uint32_t vio_sta_count_ = 0; // 当前粘性窗口内违例计数（VIO_STA count 字段）
    bool has_first_capture_ = false;
    ViolationRecord first_capture_{};
    std::vector<ViolationRecord> audit_;
};

} // namespace devapc
