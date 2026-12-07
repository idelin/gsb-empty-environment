#include "devapc/devapc.hpp"

#include <limits>
#include <utility>

namespace devapc {

namespace {
constexpr uint64_t U64_MAX = std::numeric_limits<uint64_t>::max();
} // namespace

const char* configStatusName(ConfigStatus status) noexcept {
    switch (status) {
    case ConfigStatus::Ok:              return "Ok";
    case ConfigStatus::ReservedBits:    return "ReservedBits";
    case ConfigStatus::UnknownRegister: return "UnknownRegister";
    case ConfigStatus::ReadOnlyRegister:return "ReadOnlyRegister";
    case ConfigStatus::Locked:          return "Locked";
    case ConfigStatus::InvalidMaster:   return "InvalidMaster";
    case ConfigStatus::InvalidDomain:   return "InvalidDomain";
    case ConfigStatus::InvalidSlave:    return "InvalidSlave";
    case ConfigStatus::InvalidArgument: return "InvalidArgument";
    case ConfigStatus::SlaveIndexInUse: return "SlaveIndexInUse";
    case ConfigStatus::TooManySlaves:   return "TooManySlaves";
    case ConfigStatus::WindowZeroSize:  return "WindowZeroSize";
    case ConfigStatus::WindowWrap:      return "WindowWrap";
    case ConfigStatus::WindowOverlap:   return "WindowOverlap";
    case ConfigStatus::InvalidLength:  return "InvalidLength";
    }
    return "UnknownStatus";
}

const char* violationReasonName(ViolationReason reason) noexcept {
    switch (reason) {
    case ViolationReason::None:               return "None";
    case ViolationReason::ForgedDomId:        return "ForgedDomId";
    case ViolationReason::UnknownMaster:       return "UnknownMaster";
    case ViolationReason::InvalidTransaction:  return "InvalidTransaction";
    case ViolationReason::AddressWrap:        return "AddressWrap";
    case ViolationReason::UnmappedAddress:    return "UnmappedAddress";
    case ViolationReason::CrossWindowBoundary:return "CrossWindowBoundary";
    case ViolationReason::PermissionDenied:   return "PermissionDenied";
    }
    return "UnknownReason";
}

bool permissionAllows(ApcPermission perm, bool secure, bool write) noexcept {
    switch (perm) {
    case NO_PROTECTION:
        return true; // 0b00：所有域 / 安全态 / 方向
    case SEC_RW_ONLY:
        return secure; // 0b01：非安全 R/W 一律拒绝
    case SEC_RW_NS_R:
        return secure || !write; // 0b10：非安全可读、不可写
    case FORBIDDEN:
        return false; // 0b11：全禁
    }
    return false;
}

uint32_t packApcWord(
    const std::array<ApcPermission, SLAVES_PER_APC_REG>& fields) noexcept {
    uint32_t word = 0;
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        word |= (static_cast<uint32_t>(fields[i]) & 0x3u) << (2u * i);
    }
    return word;
}

void unpackApcWord(uint32_t word,
                   std::array<ApcPermission, SLAVES_PER_APC_REG>& out) noexcept {
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        out[i] = static_cast<ApcPermission>((word >> (2u * i)) & 0x3u);
    }
}

BusTransaction BusTransaction::honest(uint32_t master_id, uint64_t address,
                                      uint32_t length, bool write) noexcept {
    BusTransaction tx;
    tx.master_id = master_id;
    tx.address = address;
    tx.length = length;
    tx.write = write;
    tx.has_presentation = false;
    return tx;
}

BusTransaction BusTransaction::spoofed(uint32_t master_id, uint8_t dom, bool secure,
                                       uint64_t address, uint32_t length,
                                       bool write) noexcept {
    BusTransaction tx;
    tx.master_id = master_id;
    tx.address = address;
    tx.length = length;
    tx.write = write;
    tx.presented_dom = dom;
    tx.presented_secure = secure;
    tx.has_presentation = true;
    return tx;
}

// ---------------------------------------------------------------------------
// 复位与锁
// ---------------------------------------------------------------------------

void DevApcEngine::systemReset() noexcept {
    dom_lock_ = false;
    apc_lock_ = false;
    masters_.fill(MasterBinding{});
    perm_.fill(std::array<ApcPermission, SLAVE_CAPACITY>{});
    windows_.clear();
    vio_sta_ = 0;
    vio_sta_count_ = 0;
    has_first_capture_ = false;
    first_capture_ = ViolationRecord{};
    audit_.clear();
}

ConfigStatus DevApcEngine::lockDom(CallerSecurity /*caller*/) {
    // 锁位置位不可逆；重复置位保持幂等。
    dom_lock_ = true;
    return ConfigStatus::Ok;
}

ConfigStatus DevApcEngine::lockApc(CallerSecurity /*caller*/) {
    apc_lock_ = true;
    return ConfigStatus::Ok;
}

// ---------------------------------------------------------------------------
// 主控域分配表
// ---------------------------------------------------------------------------

ConfigStatus DevApcEngine::setMasterDomain(uint32_t master_id, uint8_t dom) {
    if (master_id >= MASTER_COUNT) {
        return ConfigStatus::InvalidMaster;
    }
    if (dom >= DOMAIN_COUNT) {
        return ConfigStatus::InvalidDomain;
    }
    if (dom_lock_) {
        return ConfigStatus::Locked; // DOM_LOCK 永久阻断归属改写
    }
    masters_[master_id].dom = dom;
    return ConfigStatus::Ok;
}

ConfigStatus DevApcEngine::setMasterSecure(uint32_t master_id, bool secure) {
    if (master_id >= MASTER_COUNT) {
        return ConfigStatus::InvalidMaster;
    }
    if (dom_lock_) {
        return ConfigStatus::Locked;
    }
    masters_[master_id].secure = secure;
    return ConfigStatus::Ok;
}

MasterBinding DevApcEngine::masterBinding(uint32_t master_id) const noexcept {
    if (master_id >= MASTER_COUNT) {
        return MasterBinding{};
    }
    return masters_[master_id];
}

// ---------------------------------------------------------------------------
// 从属窗口与二维权限表
// ---------------------------------------------------------------------------

const SlaveWindow* DevApcEngine::findWindowAt(uint64_t address) const {
    for (const SlaveWindow& window : windows_) {
        if (window.base <= address && address < window.end()) {
            return &window;
        }
    }
    return nullptr;
}

SlaveWindow* DevApcEngine::findWindowByIndex(uint32_t slave_index) {
    for (SlaveWindow& window : windows_) {
        if (window.slave_index == slave_index) {
            return &window;
        }
    }
    return nullptr;
}

ConfigStatus DevApcEngine::addSlaveWindow(const SlaveWindowConfig& config) {
    if (apc_lock_) {
        return ConfigStatus::Locked; // APC_LOCK 永久阻断从属配置改写
    }
    if (config.size == 0) {
        return ConfigStatus::WindowZeroSize;
    }
    // 无符号溢出检测：base + size 必须可在 uint64 内表示（排他上界）。
    if (config.base > U64_MAX - config.size) {
        return ConfigStatus::WindowWrap;
    }
    const uint64_t end = config.base + config.size;

    uint32_t slave_index = config.slave_index;
    if (slave_index == K_AUTO_SLAVE_INDEX) {
        bool used[SLAVE_CAPACITY] = {};
        for (const SlaveWindow& window : windows_) {
            used[window.slave_index] = true;
        }
        slave_index = SLAVE_CAPACITY;
        for (uint32_t i = 0; i < SLAVE_CAPACITY; ++i) {
            if (!used[i]) {
                slave_index = i;
                break;
            }
        }
        if (slave_index == SLAVE_CAPACITY) {
            return ConfigStatus::TooManySlaves;
        }
    } else {
        if (slave_index >= SLAVE_CAPACITY) {
            return ConfigStatus::InvalidSlave;
        }
        if (findWindowByIndex(slave_index) != nullptr) {
            return ConfigStatus::SlaveIndexInUse;
        }
    }

    // 地址窗口两两不得重叠（端点相接 [b,e) 与 [e,...) 合法）。
    for (const SlaveWindow& other : windows_) {
        const uint64_t other_end = other.end();
        if (config.base < other_end && other.base < end) {
            return ConfigStatus::WindowOverlap;
        }
    }

    SlaveWindow window;
    window.slave_index = slave_index;
    window.name = config.name;
    window.base = config.base;
    window.size = config.size;
    window.perm = config.perm;
    windows_.push_back(std::move(window));

    for (uint32_t dom = 0; dom < DOMAIN_COUNT; ++dom) {
        perm_[dom][slave_index] = config.perm[dom];
    }
    return ConfigStatus::Ok;
}

ConfigStatus DevApcEngine::addSlaveWindow(const std::string& name, uint64_t base,
                                          uint64_t size,
                                          ApcPermission default_perm) {
    SlaveWindowConfig config;
    config.name = name;
    config.base = base;
    config.size = size;
    config.perm.fill(default_perm);
    return addSlaveWindow(config);
}

ConfigStatus DevApcEngine::setWindowRange(uint32_t slave_index, uint64_t base,
                                         uint64_t size) {
    SlaveWindow* window = findWindowByIndex(slave_index);
    if (window == nullptr) {
        return ConfigStatus::InvalidSlave;
    }
    if (apc_lock_) {
        return ConfigStatus::Locked;
    }
    if (size == 0) {
        return ConfigStatus::WindowZeroSize;
    }
    if (base > U64_MAX - size) {
        return ConfigStatus::WindowWrap;
    }
    const uint64_t end = base + size;

    for (const SlaveWindow& other : windows_) {
        if (other.slave_index == slave_index) {
            continue;
        }
        const uint64_t other_end = other.end();
        if (base < other_end && other.base < end) {
            return ConfigStatus::WindowOverlap;
        }
    }

    window->base = base;
    window->size = size;
    return ConfigStatus::Ok;
}

ConfigStatus DevApcEngine::setPermission(uint8_t dom, uint32_t slave_index,
                                        ApcPermission perm) {
    if (dom >= DOMAIN_COUNT) {
        return ConfigStatus::InvalidDomain;
    }
    if (slave_index >= SLAVE_CAPACITY) {
        return ConfigStatus::InvalidSlave;
    }
    if (apc_lock_) {
        return ConfigStatus::Locked;
    }
    perm_[dom][slave_index] = perm;
    return ConfigStatus::Ok;
}

ApcPermission DevApcEngine::permission(uint8_t dom, uint32_t slave_index) const noexcept {
    if (dom >= DOMAIN_COUNT || slave_index >= SLAVE_CAPACITY) {
        return NO_PROTECTION;
    }
    return perm_[dom][slave_index];
}

uint32_t DevApcEngine::apcRegisterWord(uint8_t dom, uint8_t group) const noexcept {
    if (dom >= DOMAIN_COUNT || group >= APC_GROUPS_PER_DOMAIN) {
        return 0;
    }
    std::array<ApcPermission, SLAVES_PER_APC_REG> fields{};
    const uint32_t base_slave = static_cast<uint32_t>(group) * SLAVES_PER_APC_REG;
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        fields[i] = perm_[dom][base_slave + i];
    }
    return packApcWord(fields);
}

ConfigStatus DevApcEngine::writeApcRegister(uint8_t dom, uint8_t group, uint32_t word,
                                            CallerSecurity /*caller*/) {
    if (dom >= DOMAIN_COUNT) {
        return ConfigStatus::InvalidDomain;
    }
    if (group >= APC_GROUPS_PER_DOMAIN) {
        return ConfigStatus::InvalidArgument;
    }
    if (apc_lock_) {
        return ConfigStatus::Locked;
    }
    std::array<ApcPermission, SLAVES_PER_APC_REG> fields{};
    unpackApcWord(word, fields);
    const uint32_t base_slave = static_cast<uint32_t>(group) * SLAVES_PER_APC_REG;
    for (uint32_t i = 0; i < SLAVES_PER_APC_REG; ++i) {
        perm_[dom][base_slave + i] = fields[i];
    }
    return ConfigStatus::Ok;
}

// ---------------------------------------------------------------------------
// 寄存器文件
// ---------------------------------------------------------------------------

uint32_t DevApcEngine::packMasDomRegister(uint32_t register_index) const noexcept {
    uint32_t word = 0;
    const uint32_t base_master = register_index * 8u;
    for (uint32_t i = 0; i < 8; ++i) {
        const uint32_t master = base_master + i;
        if (master < MASTER_COUNT) {
            word |= static_cast<uint32_t>(masters_[master].dom) << (4u * i);
        }
    }
    return word;
}

uint32_t DevApcEngine::packVioDbgInfo(const ViolationRecord& r) noexcept {
    uint32_t word = 0;
    word |= static_cast<uint32_t>(r.reason) & 0x0Fu;
    word |= (static_cast<uint32_t>(r.presented_dom) & 0x0Fu) << 4;
    if (r.presented_secure) {
        word |= 1u << 8;
    }
    if (r.has_presentation) {
        word |= 1u << 9;
    }
    word |= (r.window_slave_index & 0x3Fu) << 16;
    word |= (static_cast<uint32_t>(r.permission) & 0x3u) << 22;
    if (r.is_write) {
        word |= 1u << 24;
    }
    return word;
}

uint32_t DevApcEngine::packVioDbgMaster(const ViolationRecord& r) noexcept {
    uint32_t word = r.master_id & 0xFFu;
    word |= (static_cast<uint32_t>(r.bound_dom) & 0x0Fu) << 8;
    if (r.bound_secure) {
        word |= 1u << 12;
    }
    return word;
}

ConfigStatus DevApcEngine::writeRegister(uint32_t offset, uint32_t value,
                                         CallerSecurity caller) {
    (void)caller; // 锁策略对安全侧与非安全侧一致：置位后一律阻断。

    switch (offset) {
    case REG_DOM_LOCK: {
        if ((value & ~LOCK_BIT) != 0u) {
            return ConfigStatus::ReservedBits;
        }
        if (dom_lock_) {
            return ConfigStatus::Locked; // 写 0 不能清除，写 1 也不改变状态
        }
        if ((value & LOCK_BIT) != 0u) {
            dom_lock_ = true;
        }
        return ConfigStatus::Ok;
    }

    case REG_APC_LOCK: {
        if ((value & ~LOCK_BIT) != 0u) {
            return ConfigStatus::ReservedBits;
        }
        if (apc_lock_) {
            return ConfigStatus::Locked;
        }
        if ((value & LOCK_BIT) != 0u) {
            apc_lock_ = true;
        }
        return ConfigStatus::Ok;
    }

    case REG_VIO_STA: {
        if ((value & ~VIO_STA_WRITE_MASK) != 0u) {
            return ConfigStatus::ReservedBits;
        }
        if (value != 0u) {
            clearVioStatus(); // W1C：写任意状态位清除粘性状态与首次捕获
        }
        return ConfigStatus::Ok;
    }

    case REG_VIO_DBG_INFO:
    case REG_VIO_DBG_ADDR_LO:
    case REG_VIO_DBG_ADDR_HI:
    case REG_VIO_DBG_MASTER:
        return ConfigStatus::ReadOnlyRegister;

    case REG_MAS_SEC_ATTR: {
        if ((value & ~MAS_SEC_ATTR_VALID_MASK) != 0u) {
            return ConfigStatus::ReservedBits; // 高 16 位保留
        }
        if (dom_lock_) {
            return ConfigStatus::Locked;
        }
        for (uint32_t i = 0; i < MASTER_COUNT; ++i) {
            masters_[i].secure = ((value >> i) & 1u) != 0u;
        }
        return ConfigStatus::Ok;
    }

    case REG_MAS_DOM_0:
    case REG_MAS_DOM_1: {
        if (dom_lock_) {
            return ConfigStatus::Locked;
        }
        const uint32_t register_index = (offset - REG_MAS_DOM_0) / 4u;
        const uint32_t base_master = register_index * 8u;
        for (uint32_t i = 0; i < 8; ++i) {
            const uint32_t master = base_master + i;
            if (master < MASTER_COUNT) {
                masters_[master].dom = static_cast<uint8_t>((value >> (4u * i)) & 0xFu);
            }
        }
        return ConfigStatus::Ok;
    }

    default:
        break;
    }

    if (offset >= REG_APC_BASE && offset < REG_APC_END) {
        const uint32_t relative = offset - REG_APC_BASE;
        if ((relative & 0x3u) != 0u) {
            return ConfigStatus::UnknownRegister; // 寄存器按 32 位对齐
        }
        const uint32_t index = relative / 4u;
        const uint8_t dom = static_cast<uint8_t>(index / APC_GROUPS_PER_DOMAIN);
        const uint8_t group = static_cast<uint8_t>(index % APC_GROUPS_PER_DOMAIN);
        return writeApcRegister(dom, group, value, caller);
    }

    return ConfigStatus::UnknownRegister;
}

uint32_t DevApcEngine::readRegister(uint32_t offset) const noexcept {
    switch (offset) {
    case REG_DOM_LOCK:
        return dom_lock_ ? LOCK_BIT : 0u;
    case REG_APC_LOCK:
        return apc_lock_ ? LOCK_BIT : 0u;
    case REG_VIO_STA:
        return vio_sta_;
    case REG_VIO_DBG_INFO:
        return has_first_capture_ ? packVioDbgInfo(first_capture_) : 0u;
    case REG_VIO_DBG_ADDR_LO:
        return has_first_capture_ ? static_cast<uint32_t>(first_capture_.address) : 0u;
    case REG_VIO_DBG_ADDR_HI:
        return has_first_capture_
                   ? static_cast<uint32_t>(first_capture_.address >> 32)
                   : 0u;
    case REG_VIO_DBG_MASTER:
        return has_first_capture_ ? packVioDbgMaster(first_capture_) : 0u;
    case REG_MAS_SEC_ATTR: {
        uint32_t value = 0;
        for (uint32_t i = 0; i < MASTER_COUNT; ++i) {
            if (masters_[i].secure) {
                value |= 1u << i;
            }
        }
        return value;
    }
    case REG_MAS_DOM_0:
        return packMasDomRegister(0);
    case REG_MAS_DOM_1:
        return packMasDomRegister(1);
    default:
        break;
    }

    if (offset >= REG_APC_BASE && offset < REG_APC_END) {
        const uint32_t relative = offset - REG_APC_BASE;
        if ((relative & 0x3u) != 0u) {
            return 0u;
        }
        const uint32_t index = relative / 4u;
        const uint8_t dom = static_cast<uint8_t>(index / APC_GROUPS_PER_DOMAIN);
        const uint8_t group = static_cast<uint8_t>(index % APC_GROUPS_PER_DOMAIN);
        return apcRegisterWord(dom, group);
    }

    return 0u; // 未实现寄存器读返回 0（总线典型行为）
}

const ViolationRecord* DevApcEngine::firstViolation() const noexcept {
    return has_first_capture_ ? &first_capture_ : nullptr;
}

const ViolationRecord* DevApcEngine::lastViolation() const noexcept {
    return audit_.empty() ? nullptr : &audit_.back();
}

void DevApcEngine::clearVioStatus() {
    vio_sta_ = 0;
    vio_sta_count_ = 0;
    has_first_capture_ = false;
    first_capture_ = ViolationRecord{};
}

// ---------------------------------------------------------------------------
// 违例记录与总线仲裁
// ---------------------------------------------------------------------------

void DevApcEngine::appendViolation(const ViolationRecord& record) {
    audit_.push_back(record);
    ++vio_sta_count_;
    if (vio_sta_count_ > 0xFFFFu) {
        vio_sta_count_ = 0xFFFFu; // 计数字段饱和
    }

    vio_sta_ |= VIO_STA_PENDING;
    switch (record.reason) {
    case ViolationReason::PermissionDenied:
        vio_sta_ |= VIO_STA_PERM_DENIED;
        break;
    case ViolationReason::CrossWindowBoundary:
        vio_sta_ |= VIO_STA_BOUNDARY;
        break;
    case ViolationReason::ForgedDomId:
        vio_sta_ |= VIO_STA_FORGED;
        break;
    case ViolationReason::UnmappedAddress:
        vio_sta_ |= VIO_STA_UNMAPPED;
        break;
    case ViolationReason::AddressWrap:
        vio_sta_ |= VIO_STA_ADDRESS_WRAP;
        break;
    default:
        break;
    }
    vio_sta_ = (vio_sta_ & ~VIO_STA_COUNT_MASK) |
               (vio_sta_count_ << VIO_STA_COUNT_SHIFT);

    // reason 字段与 VIO_DBG 首次捕获均粘性锁定本清除窗口内的第一条违例。
    if (!has_first_capture_) {
        has_first_capture_ = true;
        first_capture_ = record;
        vio_sta_ = (vio_sta_ & ~VIO_STA_REASON_MASK) |
                   (static_cast<uint32_t>(record.reason) << VIO_STA_REASON_SHIFT);
    }
}

ArbitrationResult DevApcEngine::arbitrateMaster(uint32_t master_id, uint64_t address,
                                               uint32_t length, bool write) {
    return arbitrate(BusTransaction::honest(master_id, address, length, write));
}

ArbitrationResult DevApcEngine::arbitrate(const BusTransaction& tx) {
    ArbitrationResult result;

    ViolationRecord record;
    record.sequence = audit_.size() + 1;
    record.master_id = tx.master_id;
    record.address = tx.address;
    record.length = tx.length;
    record.is_write = tx.write;
    record.presented_dom = tx.presented_dom;
    record.presented_secure = tx.presented_secure;
    record.has_presentation = tx.has_presentation;

    ViolationReason reason = ViolationReason::None;
    uint64_t first_bad_address = tx.address;
    const SlaveWindow* window = nullptr;

    if (tx.length == 0) {
        reason = ViolationReason::InvalidTransaction;
    } else if (tx.master_id >= MASTER_COUNT) {
        reason = ViolationReason::UnknownMaster;
    } else {
        const MasterBinding& binding = masters_[tx.master_id];
        record.bound_dom = binding.dom;
        record.bound_secure = binding.secure;

        // 事务区间 [address, address+length) 的 64 位回绕检测。
        const uint64_t range_end = tx.address + static_cast<uint64_t>(tx.length);
        const bool range_wrapped = range_end < tx.address;

        // 伪造校验：事务呈现身份必须与 MAS 表真实绑定一致。
        const bool forged =
            tx.has_presentation &&
            (tx.presented_dom != binding.dom ||
             tx.presented_secure != binding.secure);

        window = findWindowAt(tx.address);

        if (range_wrapped) {
            reason = ViolationReason::AddressWrap;
            first_bad_address = tx.address;
        } else if (forged) {
            reason = ViolationReason::ForgedDomId;
            first_bad_address = tx.address;
        } else if (window == nullptr) {
            reason = ViolationReason::UnmappedAddress;
            first_bad_address = tx.address;
        } else {
            record.window_slave_index = window->slave_index;
            record.window_name = window->name;
            record.permission = perm_[binding.dom][window->slave_index];

            const uint64_t window_end = window->end();
            if (range_end > window_end) {
                // 突发越过所属窗口排他上界：整笔阻断，首个坏字节即窗口边界。
                reason = ViolationReason::CrossWindowBoundary;
                first_bad_address = window_end;
            } else if (!permissionAllows(record.permission, binding.secure,
                                         tx.write)) {
                // 矩阵裁决拒绝（首个拍访问即违例，地址为事务起始地址）。
                reason = ViolationReason::PermissionDenied;
                first_bad_address = tx.address;
            }
        }
    }

    if (reason == ViolationReason::None) {
        result.allowed = true;
        result.reason = ViolationReason::None;
        return result;
    }

    record.reason = reason;
    record.address = first_bad_address;
    appendViolation(record);

    result.allowed = false;
    result.reason = reason;
    result.violation = record;
    return result;
}

} // namespace devapc
