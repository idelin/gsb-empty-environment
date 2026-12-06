#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace nios2 {

inline constexpr std::uint32_t kPageShift = 12u;
inline constexpr std::uint32_t kPageSize = 1u << kPageShift;
inline constexpr std::uint32_t kPageOffsetMask = kPageSize - 1u;
inline constexpr std::uint32_t kVirtualPageNumberMask = 0x000FFFFFu;
inline constexpr std::uint32_t kPhysicalFrameNumberMask = 0x000FFFFFu;
inline constexpr std::uint32_t kMaxPid = 0x3FFFu;
inline constexpr std::uint16_t kMaxTlbEntries = 256u;
inline constexpr std::uint8_t kMaxTlbWays = 16u;

namespace detail {

inline constexpr std::uint32_t kPteAddrVpnShift = 2u;
inline constexpr std::uint32_t kPteAddrVpnMask = kVirtualPageNumberMask << kPteAddrVpnShift;
inline constexpr std::uint32_t kPteAddrPtBaseShift = 22u;
inline constexpr std::uint32_t kPteAddrPtBaseMask = 0x3FFu << kPteAddrPtBaseShift;

inline constexpr std::uint32_t kTlbAccPfnMask = kPhysicalFrameNumberMask;
inline constexpr std::uint32_t kTlbAccGlobal = 1u << 20;
inline constexpr std::uint32_t kTlbAccExecute = 1u << 21;
inline constexpr std::uint32_t kTlbAccWrite = 1u << 22;
inline constexpr std::uint32_t kTlbAccRead = 1u << 23;
inline constexpr std::uint32_t kTlbAccCacheable = 1u << 24;
inline constexpr std::uint32_t kTlbAccIgShift = 25u;
inline constexpr std::uint32_t kTlbAccIgMask = 0x7Fu << kTlbAccIgShift;

inline constexpr std::uint32_t kTlbMiscData = 1u << 0;
inline constexpr std::uint32_t kTlbMiscPermission = 1u << 1;
inline constexpr std::uint32_t kTlbMiscBad = 1u << 2;
inline constexpr std::uint32_t kTlbMiscDouble = 1u << 3;
inline constexpr std::uint32_t kTlbMiscPidShift = 4u;
inline constexpr std::uint32_t kTlbMiscPidMask = 0x3FFFu << kTlbMiscPidShift;
inline constexpr std::uint32_t kTlbMiscWrite = 1u << 18;
inline constexpr std::uint32_t kTlbMiscRead = 1u << 19;
inline constexpr std::uint32_t kTlbMiscWayShift = 20u;
inline constexpr std::uint32_t kTlbMiscWayMask = 0xFu << kTlbMiscWayShift;
inline constexpr std::uint32_t kTlbMiscEcc = 1u << 24;
inline constexpr std::uint32_t kTlbMiscWritableMask =
    kTlbMiscPidMask | kTlbMiscWrite | kTlbMiscRead | kTlbMiscWayMask;
inline constexpr std::uint32_t kTlbMiscExceptionMask =
    kTlbMiscData | kTlbMiscPermission | kTlbMiscBad | kTlbMiscDouble;

}

enum class Register : std::uint8_t {
    PteAddr = 8u,
    TlbAcc = 9u,
    TlbMisc = 10u,
    PTEADDR = PteAddr,
    TLBACC = TlbAcc,
    TLBMISC = TlbMisc
};

inline constexpr Register PTEADDR = Register::PteAddr;
inline constexpr Register TLBACC = Register::TlbAcc;
inline constexpr Register TLBMISC = Register::TlbMisc;

enum class AccessType : std::uint8_t {
    Read = 0u,
    Write = 1u,
    Execute = 2u,
    InstructionFetch = Execute,
    READ = Read,
    WRITE = Write,
    EXECUTE = Execute
};

inline constexpr AccessType kRead = AccessType::Read;
inline constexpr AccessType kWrite = AccessType::Write;
inline constexpr AccessType kExecute = AccessType::Execute;

using Access = AccessType;

enum class Privilege : std::uint8_t {
    User = 0u,
    Supervisor = 1u,
    USER = User,
    SUPERVISOR = Supervisor
};

using Mode = Privilege;

enum class ExceptionCause : std::uint8_t {
    None = 0u,
    SupervisorOnlyInstruction = 1u,
    SupervisorOnlyInstructionAddress = 2u,
    SupervisorOnlyDataAddress = 3u,
    TlbMiss = 4u,
    DoubleTlbMiss = 5u,
    TlbPermission = 6u,
    AliasConflict = 7u,
    CrossPageViolation = 8u,
    InvalidControlState = 9u,
    ConfigurationError = 10u,
    BadVirtualAddress = 11u,
    TLBMiss = TlbMiss,
    DoubleTLBMiss = DoubleTlbMiss,
    TLBPermission = TlbPermission,
    PermissionViolation = TlbPermission,
    TLBAliasConflict = AliasConflict,
    SupervisorOnlyInst = SupervisorOnlyInstruction
};

using Cause = ExceptionCause;

inline constexpr ExceptionCause kPermissionViolation = ExceptionCause::TlbPermission;

struct ExceptionState {
    bool latched = false;
    ExceptionCause cause = ExceptionCause::None;
    int nios_cause = -1;
    std::uint32_t address = 0u;
    std::uint32_t request_address = 0u;
    std::uint32_t fault_page = 0u;
    std::uint32_t size = 1u;
    std::uint32_t pid = 0u;
    AccessType access = AccessType::Read;
    std::uint8_t way = 0u;
    bool data_access = false;
    bool permission_violation = false;
    bool bad_address = false;
    bool double_miss = false;
    bool cross_page = false;
    bool alias_conflict = false;
    std::uint32_t occurrences = 0u;

    explicit operator bool() const noexcept { return latched; }
};

struct Translation {
    bool valid = false;
    bool ok = false;
    bool bypassed = false;
    bool crossed_page = false;
    bool cacheable = false;
    std::uint32_t virtual_address = 0u;
    std::uint32_t physical_address = 0u;
    std::uint32_t size = 1u;
    std::uint32_t vpn = 0u;
    std::uint32_t pfn = 0u;
    std::uint32_t page_offset = 0u;
    std::uint32_t pid = 0u;
    std::uint32_t fault_address = 0u;
    std::uint8_t fault_way = 0u;
    ExceptionCause cause = ExceptionCause::None;

    explicit operator bool() const noexcept { return valid && ok; }
};

struct Config {
    std::uint8_t pid_bits = 8u;
    std::uint16_t entries = 16u;
    std::uint8_t ways = 1u;
    bool enforce_control_privilege = true;
    bool enforce_partition_privilege = true;
    bool bypass_supervisor_partitions = false;
    bool reject_cross_way_alias = true;
    bool reject_cache_alias = false;
    bool check_cross_page = true;
    bool require_contiguous_cross_page = false;
};

struct TlbEntry {
    std::uint32_t vpn = 0u;
    std::uint32_t pfn = 0u;
    std::uint16_t pid = 0u;
    bool valid = true;
    bool global = false;
    bool cacheable = false;
    bool read = false;
    bool write = false;
    bool execute = false;
    std::uint8_t ig = 0u;

    TlbEntry() = default;

    TlbEntry(std::uint32_t virtual_page_number,
             std::uint32_t physical_frame_number,
             std::uint16_t process_id = 0u,
             bool is_global = false,
             bool readable = true,
             bool writable = false,
             bool executable = false,
             bool is_cacheable = true,
             std::uint8_t implementation_bits = 0u)
        : vpn(virtual_page_number),
          pfn(physical_frame_number),
          pid(process_id),
          valid(true),
          global(is_global),
          cacheable(is_cacheable),
          read(readable),
          write(writable),
          execute(executable),
          ig(implementation_bits) {}

    bool allows(AccessType access_type) const noexcept {
        switch (access_type) {
        case AccessType::Read:
            return read;
        case AccessType::Write:
            return write;
        case AccessType::Execute:
            return execute;
        }
        return false;
    }
};

struct Snapshot {
    Config config;
    std::array<TlbEntry, kMaxTlbEntries> entries{};
    std::array<bool, kMaxTlbEntries> occupied{};
    std::uint32_t pteaddr = 0u;
    std::uint32_t tlbacc = 0u;
    std::uint32_t tlbmisc = 0u;
    Privilege privilege = Privilege::Supervisor;
    ExceptionState exception;
    bool exception_in_progress = false;
    bool configured = true;
};

class TlbIsolationEngine {
public:
    static constexpr std::size_t max_entries = kMaxTlbEntries;
    static constexpr std::uint8_t max_ways = kMaxTlbWays;

    TlbIsolationEngine() noexcept = default;

    explicit TlbIsolationEngine(const Config& config) noexcept {
        configured_ = false;
        configure(config);
    }

    TlbIsolationEngine(std::uint16_t entries,
                       std::uint8_t ways,
                       std::uint8_t pid_bits = 8u) noexcept {
        Config config;
        config.entries = entries;
        config.ways = ways;
        config.pid_bits = pid_bits;
        configured_ = false;
        configure(config);
    }

    bool configure(const Config& config) noexcept {
        if (!validConfig(config)) {
            recordFault(ExceptionCause::ConfigurationError, 0u, 0u, 1u,
                        AccessType::Execute, 0u);
            return false;
        }
        config_ = config;
        sets_ = static_cast<std::uint16_t>(config_.entries / config_.ways);
        clearTlb();
        pteaddr_ = 0u;
        tlbacc_ = 0u;
        tlbmisc_ = 0u;
        exception_in_progress_ = false;
        exception_ = ExceptionState{};
        configured_ = true;
        return true;
    }

    void reset() noexcept {
        clearTlb();
        pteaddr_ = 0u;
        tlbacc_ = 0u;
        tlbmisc_ = 0u;
        privilege_ = Privilege::Supervisor;
        exception_in_progress_ = false;
        exception_ = ExceptionState{};
    }

    bool configured() const noexcept { return configured_; }
    const Config& config() const noexcept { return config_; }
    std::uint16_t sets() const noexcept { return sets_; }
    std::uint8_t ways() const noexcept { return config_.ways; }
    std::uint16_t entryCount() const noexcept { return config_.entries; }
    std::uint32_t pidMask() const noexcept {
        return (1u << config_.pid_bits) - 1u;
    }

    void setPrivilege(Privilege privilege) noexcept { privilege_ = privilege; }
    void setSupervisor(bool supervisor) noexcept {
        privilege_ = supervisor ? Privilege::Supervisor : Privilege::User;
    }
    Privilege privilege() const noexcept { return privilege_; }
    bool isSupervisor() const noexcept { return privilege_ == Privilege::Supervisor; }

    bool setPid(std::uint32_t pid) noexcept {
        if (!configured_) {
            recordFault(ExceptionCause::ConfigurationError, 0u, 0u, 1u,
                        AccessType::Execute, 0u);
            return false;
        }
        if (!authorizeControlWrite(0u)) {
            return false;
        }
        if (pid > pidMask()) {
            recordFault(ExceptionCause::InvalidControlState, 0u, 0u, 1u,
                        AccessType::Execute, way());
            return false;
        }
        tlbmisc_ = (tlbmisc_ & ~detail::kTlbMiscPidMask) |
                   ((pid & kMaxPid) << detail::kTlbMiscPidShift);
        tlbmisc_ &= ~detail::kTlbMiscRead;
        return true;
    }

    bool setCurrentPid(std::uint32_t pid) noexcept { return setPid(pid); }
    bool switchPid(std::uint32_t pid) noexcept { return setPid(pid); }
    std::uint32_t pid() const noexcept {
        return (tlbmisc_ & detail::kTlbMiscPidMask) >> detail::kTlbMiscPidShift;
    }
    std::uint32_t currentPid() const noexcept { return pid(); }

    void setExceptionInProgress(bool in_progress) noexcept {
        exception_in_progress_ = in_progress;
    }
    bool exceptionInProgress() const noexcept { return exception_in_progress_; }

    bool writePteAddr(std::uint32_t value) noexcept {
        if (!authorizeControlWrite(0u)) {
            return false;
        }
        pteaddr_ = value & (detail::kPteAddrVpnMask | detail::kPteAddrPtBaseMask);
        return true;
    }

    bool writePteaddr(std::uint32_t value) noexcept { return writePteAddr(value); }

    std::uint32_t readPteAddr() const noexcept { return pteaddr_; }
    std::uint32_t pteAddr() const noexcept { return pteaddr_; }
    std::uint32_t pteaddr() const noexcept { return pteaddr_; }

    bool writeTlbAcc(std::uint32_t value) noexcept {
        if (!authorizeControlWrite(0u)) {
            return false;
        }

        if ((tlbmisc_ & detail::kTlbMiscWrite) == 0u) {
            tlbacc_ = value;
            return true;
        }

        TlbEntry candidate = decodeTlbAcc(value);
        candidate.vpn = vpnFromPteAddr(pteaddr_);
        candidate.pid = static_cast<std::uint16_t>(pid());
        candidate.ig = static_cast<std::uint8_t>(
            (value & detail::kTlbAccIgMask) >> detail::kTlbAccIgShift);
        candidate.valid = true;

        const std::uint8_t target_way = way();
        const std::uint32_t address = candidate.vpn << kPageShift;
        const std::uint16_t target_set = setForVpn(candidate.vpn);
        const std::uint16_t target_index = indexOf(target_set, target_way);

        if (!validWay(target_way) || !validEntry(candidate)) {
            recordFault(ExceptionCause::InvalidControlState, address, address, 1u,
                        AccessType::Execute, target_way);
            return false;
        }

        if (hasCrossWayAlias(candidate, target_index) ||
            hasCacheAlias(candidate, target_index)) {
            recordFault(ExceptionCause::AliasConflict, address, address, 1u,
                        AccessType::Execute, target_way);
            return false;
        }

        entries_[target_index] = candidate;
        occupied_[target_index] = true;
        tlbacc_ = value;
        incrementWay();
        return true;
    }

    bool writeTlbacc(std::uint32_t value) noexcept { return writeTlbAcc(value); }

    std::uint32_t readTlbAcc() const noexcept { return tlbacc_; }
    std::uint32_t tlbAcc() const noexcept { return tlbacc_; }
    std::uint32_t tlbacc() const noexcept { return tlbacc_; }

    bool writeTlbMisc(std::uint32_t value) noexcept {
        if (!authorizeControlWrite(0u)) {
            return false;
        }

        const std::uint8_t requested_way = wayFromValue(value);
        if (!validWay(requested_way)) {
            recordFault(ExceptionCause::InvalidControlState, 0u, 0u, 1u,
                        AccessType::Execute, requested_way);
            return false;
        }

        std::uint32_t candidate = (tlbmisc_ & ~detail::kTlbMiscWritableMask) |
                                  (value & detail::kTlbMiscWritableMask);
        candidate &= ~detail::kTlbMiscRead;
        std::uint32_t next_pteaddr = pteaddr_;
        std::uint32_t next_tlbacc = tlbacc_;

        if ((value & detail::kTlbMiscRead) != 0u) {
            const std::uint16_t target_set = setForVpn(vpnFromPteAddr(pteaddr_));
            const std::uint16_t target_index = indexOf(target_set, requested_way);

            TlbEntry entry;
            if (occupied_[target_index]) {
                entry = entries_[target_index];
            } else {
                entry = TlbEntry{};
                entry.vpn = 0u;
                entry.pfn = 0u;
                entry.pid = 0u;
                entry.read = false;
                entry.write = false;
                entry.execute = false;
                entry.global = false;
                entry.cacheable = false;
            }

            const std::uint32_t ig = tlbacc_ & detail::kTlbAccIgMask;
            next_pteaddr =
                (pteaddr_ & detail::kPteAddrPtBaseMask) |
                ((entry.vpn & kVirtualPageNumberMask) << detail::kPteAddrVpnShift);
            next_tlbacc = encodeTlbAcc(entry) | ig;
            candidate = (candidate & ~detail::kTlbMiscPidMask) |
                        ((entry.pid & kMaxPid) << detail::kTlbMiscPidShift);
        }

        const std::uint32_t candidate_pid =
            (candidate & detail::kTlbMiscPidMask) >> detail::kTlbMiscPidShift;
        if (candidate_pid > pidMask()) {
            recordFault(ExceptionCause::InvalidControlState, 0u, 0u, 1u,
                        AccessType::Execute, requested_way);
            return false;
        }

        pteaddr_ = next_pteaddr;
        tlbacc_ = next_tlbacc;
        tlbmisc_ = candidate;
        return true;
    }

    bool writeTlbmisc(std::uint32_t value) noexcept { return writeTlbMisc(value); }

    std::uint32_t readTlbMisc() const noexcept {
        return tlbmisc_ & ~detail::kTlbMiscRead;
    }
    std::uint32_t tlbMisc() const noexcept { return readTlbMisc(); }
    std::uint32_t tlbmisc() const noexcept { return readTlbMisc(); }

    bool writeControlRegister(Register reg, std::uint32_t value) noexcept {
        switch (reg) {
        case Register::PteAddr:
            return writePteAddr(value);
        case Register::TlbAcc:
            return writeTlbAcc(value);
        case Register::TlbMisc:
            return writeTlbMisc(value);
        }
        recordFault(ExceptionCause::InvalidControlState, 0u, 0u, 1u,
                    AccessType::Execute, 0u);
        return false;
    }

    bool write(Register reg, std::uint32_t value) noexcept {
        return writeControlRegister(reg, value);
    }

    bool wrctl(Register reg, std::uint32_t value) noexcept {
        return writeControlRegister(reg, value);
    }

    std::uint32_t readControlRegister(Register reg) const noexcept {
        switch (reg) {
        case Register::PteAddr:
            return pteaddr_;
        case Register::TlbAcc:
            return tlbacc_;
        case Register::TlbMisc:
            return readTlbMisc();
        }
        return 0u;
    }

    std::uint32_t read(Register reg) const noexcept { return readControlRegister(reg); }
    std::uint32_t rdctl(Register reg) const noexcept { return readControlRegister(reg); }

    bool map(std::uint8_t way, const TlbEntry& entry) noexcept {
        if (!configured_) {
            recordFault(ExceptionCause::ConfigurationError, 0u, 0u, 1u,
                        AccessType::Execute, way);
            return false;
        }
        if (!validWay(way)) {
            recordFault(ExceptionCause::InvalidControlState, entry.vpn << kPageShift,
                        entry.vpn << kPageShift, 1u, AccessType::Execute, way);
            return false;
        }

        const std::uint16_t target_set = setForVpn(entry.vpn);
        const std::uint16_t target_index = indexOf(target_set, way);

        if (!entry.valid) {
            occupied_[target_index] = false;
            entries_[target_index] = TlbEntry{};
            return true;
        }

        if (!validEntry(entry) || entry.pid > pidMask()) {
            recordFault(ExceptionCause::InvalidControlState, entry.vpn << kPageShift,
                        entry.vpn << kPageShift, 1u, AccessType::Execute, way);
            return false;
        }

        if (hasCrossWayAlias(entry, target_index) ||
            hasCacheAlias(entry, target_index)) {
            recordFault(ExceptionCause::AliasConflict, entry.vpn << kPageShift,
                        entry.vpn << kPageShift, 1u, AccessType::Execute, way);
            return false;
        }

        entries_[target_index] = entry;
        occupied_[target_index] = true;
        return true;
    }

    bool map(const TlbEntry& entry, std::uint8_t way = 0u) noexcept {
        return map(way, entry);
    }

    bool insert(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool insert(const TlbEntry& entry, std::uint8_t way = 0u) noexcept {
        return map(way, entry);
    }

    bool addEntry(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool mapEntry(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool writeEntry(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool mapPage(std::uint8_t way,
                 std::uint32_t vpn,
                 std::uint32_t pfn,
                 std::uint16_t pid = 0u,
                 bool global = false,
                 bool read = true,
                 bool write = false,
                 bool execute = false,
                 bool cacheable = true,
                 std::uint8_t ig = 0u) noexcept {
        TlbEntry entry(vpn, pfn, pid, global, read, write, execute, cacheable, ig);
        return map(way, entry);
    }

    bool addMapping(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool install(std::uint8_t way, const TlbEntry& entry) noexcept {
        return map(way, entry);
    }

    bool invalidate(std::uint8_t way, std::uint32_t vpn) noexcept {
        if (!validWay(way) || vpn > kVirtualPageNumberMask) {
            return false;
        }
        const std::uint16_t target_set = setForVpn(vpn);
        const std::uint16_t target_index = indexOf(target_set, way);
        occupied_[target_index] = false;
        entries_[target_index] = TlbEntry{};
        return true;
    }

    std::uint16_t invalidatePage(std::uint32_t vpn, std::uint16_t pid_value) noexcept {
        std::uint16_t invalidated = 0u;
        if (vpn > kVirtualPageNumberMask) {
            return 0u;
        }
        const std::uint16_t target_set = setForVpn(vpn);
        for (std::uint8_t way_value = 0u; way_value < config_.ways; ++way_value) {
            const std::uint16_t index = indexOf(target_set, way_value);
            if (occupied_[index] && entries_[index].vpn == vpn &&
                (entries_[index].global || entries_[index].pid == pid_value)) {
                occupied_[index] = false;
                entries_[index] = TlbEntry{};
                ++invalidated;
            }
        }
        return invalidated;
    }

    bool clearEntry(std::uint8_t way, std::uint32_t vpn) noexcept {
        return invalidate(way, vpn);
    }

    bool invalidateWay(std::uint8_t way) noexcept {
        if (!validWay(way)) {
            return false;
        }
        for (std::uint16_t set = 0u; set < sets_; ++set) {
            const std::uint16_t index = indexOf(set, way);
            occupied_[index] = false;
            entries_[index] = TlbEntry{};
        }
        return true;
    }

    bool flushWay(std::uint8_t way) noexcept { return invalidateWay(way); }

    void flushAll() noexcept { clearTlb(); }
    void clear() noexcept { clearTlb(); }
    void flush() noexcept { clearTlb(); }

    std::uint16_t flushPid(std::uint32_t pid_value) noexcept {
        std::uint16_t flushed = 0u;
        for (std::uint16_t index = 0u; index < config_.entries; ++index) {
            if (occupied_[index] && !entries_[index].global &&
                entries_[index].pid == pid_value) {
                occupied_[index] = false;
                entries_[index] = TlbEntry{};
                ++flushed;
            }
        }
        return flushed;
    }

    bool findEntry(std::uint8_t way, std::uint32_t vpn, TlbEntry& out) const noexcept {
        if (!validWay(way) || vpn > kVirtualPageNumberMask || !configured_) {
            return false;
        }
        const std::uint16_t target_set = setForVpn(vpn);
        const std::uint16_t target_index = indexOf(target_set, way);
        if (!occupied_[target_index] || entries_[target_index].vpn != vpn) {
            return false;
        }
        out = entries_[target_index];
        return true;
    }

    bool getEntry(std::uint8_t way, std::uint32_t vpn, TlbEntry& out) const noexcept {
        return findEntry(way, vpn, out);
    }

    bool contains(std::uint8_t way, std::uint32_t vpn) const noexcept {
        TlbEntry entry;
        return findEntry(way, vpn, entry);
    }

    std::uint16_t occupiedCount() const noexcept {
        std::uint16_t count = 0u;
        for (std::uint16_t index = 0u; index < config_.entries; ++index) {
            if (occupied_[index]) {
                ++count;
            }
        }
        return count;
    }

    Translation translate(std::uint32_t virtual_address,
                          AccessType access = AccessType::Read) noexcept {
        return translateRange(virtual_address, 1u, access);
    }

    Translation translateAddress(std::uint32_t virtual_address,
                                 AccessType access = AccessType::Read) noexcept {
        return translate(virtual_address, access);
    }

    Translation lookup(std::uint32_t virtual_address,
                       AccessType access = AccessType::Read) noexcept {
        return translate(virtual_address, access);
    }

    Translation translateRange(std::uint32_t virtual_address,
                               std::uint32_t size,
                               AccessType access = AccessType::Read) noexcept {
        Translation result = evaluateRange(virtual_address, size, access);
        if (!result.valid) {
            recordFault(result.cause, result.fault_address, virtual_address, size,
                        access, result.fault_way);
            exception_.cross_page = result.crossed_page;
        }
        return result;
    }

    bool checkAccess(std::uint32_t virtual_address,
                     AccessType access = AccessType::Read,
                     std::uint32_t size = 1u) noexcept {
        return translateRange(virtual_address, size, access).valid;
    }

    bool access(std::uint32_t virtual_address,
                AccessType access_type,
                std::uint32_t size = 1u) noexcept {
        return checkAccess(virtual_address, access_type, size);
    }

    Translation probe(std::uint32_t virtual_address,
                      AccessType access = AccessType::Read,
                      std::uint32_t size = 1u) const noexcept {
        return evaluateRange(virtual_address, size, access);
    }

    bool isAccessAllowed(std::uint32_t virtual_address,
                         AccessType access = AccessType::Read,
                         std::uint32_t size = 1u) const noexcept {
        return probe(virtual_address, access, size).valid;
    }

    const ExceptionState& exceptionState() const noexcept { return exception_; }
    const ExceptionState& exception() const noexcept { return exception_; }
    bool exceptionPending() const noexcept { return exception_.latched; }
    bool hasException() const noexcept { return exception_.latched; }
    ExceptionCause exceptionCause() const noexcept { return exception_.cause; }

    ExceptionState takeException() noexcept {
        ExceptionState result = exception_;
        clearException();
        return result;
    }

    void clearException() noexcept {
        exception_ = ExceptionState{};
        exception_in_progress_ = false;
        tlbmisc_ &= ~detail::kTlbMiscExceptionMask;
    }

    Snapshot snapshot() const noexcept {
        Snapshot result;
        result.config = config_;
        result.entries = entries_;
        result.occupied = occupied_;
        result.pteaddr = pteaddr_;
        result.tlbacc = tlbacc_;
        result.tlbmisc = tlbmisc_;
        result.privilege = privilege_;
        result.exception = exception_;
        result.exception_in_progress = exception_in_progress_;
        result.configured = configured_;
        return result;
    }

    bool restore(const Snapshot& snapshot) noexcept {
        if (!validConfig(snapshot.config)) {
            return false;
        }
        config_ = snapshot.config;
        sets_ = static_cast<std::uint16_t>(config_.entries / config_.ways);
        entries_ = snapshot.entries;
        occupied_ = snapshot.occupied;
        pteaddr_ = snapshot.pteaddr;
        tlbacc_ = snapshot.tlbacc;
        tlbmisc_ = snapshot.tlbmisc;
        privilege_ = snapshot.privilege;
        exception_ = snapshot.exception;
        exception_in_progress_ = snapshot.exception_in_progress;
        configured_ = snapshot.configured;
        return true;
    }

    static TlbEntry decodeTlbAcc(std::uint32_t value) noexcept {
        TlbEntry entry;
        entry.vpn = 0u;
        entry.pfn = value & detail::kTlbAccPfnMask;
        entry.pid = 0u;
        entry.global = (value & detail::kTlbAccGlobal) != 0u;
        entry.execute = (value & detail::kTlbAccExecute) != 0u;
        entry.write = (value & detail::kTlbAccWrite) != 0u;
        entry.read = (value & detail::kTlbAccRead) != 0u;
        entry.cacheable = (value & detail::kTlbAccCacheable) != 0u;
        entry.ig = static_cast<std::uint8_t>(
            (value & detail::kTlbAccIgMask) >> detail::kTlbAccIgShift);
        entry.valid = true;
        return entry;
    }

    static std::uint32_t encodeTlbAcc(const TlbEntry& entry) noexcept {
        std::uint32_t value = entry.pfn & detail::kTlbAccPfnMask;
        if (entry.global) {
            value |= detail::kTlbAccGlobal;
        }
        if (entry.execute) {
            value |= detail::kTlbAccExecute;
        }
        if (entry.write) {
            value |= detail::kTlbAccWrite;
        }
        if (entry.read) {
            value |= detail::kTlbAccRead;
        }
        if (entry.cacheable) {
            value |= detail::kTlbAccCacheable;
        }
        value |= (static_cast<std::uint32_t>(entry.ig) << detail::kTlbAccIgShift) &
                 detail::kTlbAccIgMask;
        return value;
    }

    static std::uint8_t wayFromValue(std::uint32_t tlbmisc_value) noexcept {
        return static_cast<std::uint8_t>(
            (tlbmisc_value & detail::kTlbMiscWayMask) >> detail::kTlbMiscWayShift);
    }

    static std::uint32_t vpnFromPteAddr(std::uint32_t pteaddr_value) noexcept {
        return (pteaddr_value & detail::kPteAddrVpnMask) >> detail::kPteAddrVpnShift;
    }

    static const char* causeName(ExceptionCause cause) noexcept {
        switch (cause) {
        case ExceptionCause::None:
            return "none";
        case ExceptionCause::SupervisorOnlyInstruction:
            return "supervisor-only instruction";
        case ExceptionCause::SupervisorOnlyInstructionAddress:
            return "supervisor-only instruction address";
        case ExceptionCause::SupervisorOnlyDataAddress:
            return "supervisor-only data address";
        case ExceptionCause::TlbMiss:
            return "TLB miss";
        case ExceptionCause::DoubleTlbMiss:
            return "double TLB miss";
        case ExceptionCause::TlbPermission:
            return "TLB permission violation";
        case ExceptionCause::AliasConflict:
            return "TLB alias conflict";
        case ExceptionCause::CrossPageViolation:
            return "cross-page violation";
        case ExceptionCause::InvalidControlState:
            return "invalid control register state";
        case ExceptionCause::ConfigurationError:
            return "configuration error";
        case ExceptionCause::BadVirtualAddress:
            return "bad virtual address";
        }
        return "unknown";
    }

private:
    struct PageResolution {
        bool valid = false;
        bool bypassed = false;
        ExceptionCause cause = ExceptionCause::None;
        TlbEntry entry;
        std::uint8_t way = 0u;
        std::uint32_t page_base = 0u;
        std::uint32_t physical_page = 0u;
    };

    static bool validConfig(const Config& config) noexcept {
        if (config.pid_bits < 8u || config.pid_bits > 14u) {
            return false;
        }
        if (config.ways == 0u || config.ways > kMaxTlbWays) {
            return false;
        }
        if (config.entries < config.ways || config.entries > kMaxTlbEntries) {
            return false;
        }
        if ((config.entries % config.ways) != 0u) {
            return false;
        }
        return true;
    }

    static bool validEntry(const TlbEntry& entry) noexcept {
        return entry.vpn <= kVirtualPageNumberMask &&
               entry.pfn <= kPhysicalFrameNumberMask &&
               entry.pid <= kMaxPid &&
               entry.ig <= 0x7Fu;
    }

    bool validWay(std::uint8_t way_value) const noexcept {
        return configured_ && way_value < config_.ways;
    }

    std::uint8_t way() const noexcept { return wayFromValue(tlbmisc_); }

    std::uint16_t setForVpn(std::uint32_t vpn_value) const noexcept {
        if (sets_ == 0u) {
            return 0u;
        }
        return static_cast<std::uint16_t>(vpn_value % sets_);
    }

    std::uint16_t indexOf(std::uint16_t set, std::uint8_t way_value) const noexcept {
        return static_cast<std::uint16_t>(set * config_.ways + way_value);
    }

    void clearTlb() noexcept {
        entries_.fill(TlbEntry{});
        occupied_.fill(false);
    }

    void incrementWay() noexcept {
        const std::uint8_t next = static_cast<std::uint8_t>((way() + 1u) & 0x0Fu);
        tlbmisc_ = (tlbmisc_ & ~detail::kTlbMiscWayMask) |
                   (static_cast<std::uint32_t>(next) << detail::kTlbMiscWayShift);
    }

    bool authorizeControlWrite(std::uint32_t address) noexcept {
        if (!configured_) {
            recordFault(ExceptionCause::ConfigurationError, address, address, 1u,
                        AccessType::Execute, way());
            return false;
        }
        if (config_.enforce_control_privilege && privilege_ != Privilege::Supervisor) {
            recordFault(ExceptionCause::SupervisorOnlyInstruction, address, address, 1u,
                        AccessType::Execute, way());
            return false;
        }
        return true;
    }

    bool hasCrossWayAlias(const TlbEntry& candidate,
                          std::uint16_t target_index) const noexcept {
        if (!config_.reject_cross_way_alias) {
            return false;
        }
        for (std::uint16_t index = 0u; index < config_.entries; ++index) {
            if (index == target_index || !occupied_[index]) {
                continue;
            }
            const TlbEntry& current = entries_[index];
            if (current.vpn != candidate.vpn) {
                continue;
            }
            if (candidate.global || current.global ||
                candidate.pid == current.pid) {
                return true;
            }
        }
        return false;
    }

    bool hasCacheAlias(const TlbEntry& candidate,
                       std::uint16_t target_index) const noexcept {
        if (!config_.reject_cache_alias) {
            return false;
        }
        for (std::uint16_t index = 0u; index < config_.entries; ++index) {
            if (index == target_index || !occupied_[index]) {
                continue;
            }
            const TlbEntry& current = entries_[index];
            if (current.pfn == candidate.pfn &&
                current.cacheable != candidate.cacheable) {
                return true;
            }
        }
        return false;
    }

    PageResolution resolvePage(std::uint32_t page_address,
                               AccessType access_type) const noexcept {
        PageResolution result;
        result.page_base = page_address & ~kPageOffsetMask;

        if (!configured_) {
            result.cause = ExceptionCause::ConfigurationError;
            return result;
        }

        if (config_.enforce_partition_privilege && privilege_ == Privilege::User &&
            (page_address & 0x80000000u) != 0u) {
            result.cause = access_type == AccessType::Execute
                               ? ExceptionCause::SupervisorOnlyInstructionAddress
                               : ExceptionCause::SupervisorOnlyDataAddress;
            return result;
        }

        if (config_.bypass_supervisor_partitions &&
            privilege_ == Privilege::Supervisor &&
            (page_address & 0xC0000000u) == 0xC0000000u) {
            result.valid = true;
            result.bypassed = true;
            result.physical_page = page_address & 0x1FFFFFFFu;
            return result;
        }

        const std::uint32_t vpn_value = (page_address >> kPageShift) & kVirtualPageNumberMask;
        const std::uint16_t target_set = setForVpn(vpn_value);
        const std::uint32_t active_pid = pid();
        std::uint16_t matches = 0u;
        std::uint8_t matched_way = 0u;

        for (std::uint8_t way_value = 0u; way_value < config_.ways; ++way_value) {
            const std::uint16_t index = indexOf(target_set, way_value);
            if (!occupied_[index]) {
                continue;
            }
            const TlbEntry& entry = entries_[index];
            if (entry.valid && entry.vpn == vpn_value &&
                (entry.global || entry.pid == active_pid)) {
                ++matches;
                matched_way = way_value;
                result.entry = entry;
            }
        }

        if (matches == 0u) {
            result.cause = ExceptionCause::TlbMiss;
            return result;
        }
        if (matches > 1u) {
            result.cause = ExceptionCause::AliasConflict;
            result.way = matched_way;
            return result;
        }
        if (!result.entry.allows(access_type)) {
            result.cause = ExceptionCause::TlbPermission;
            result.way = matched_way;
            return result;
        }

        result.valid = true;
        result.way = matched_way;
        result.physical_page = result.entry.pfn << kPageShift;
        return result;
    }

    Translation evaluateRange(std::uint32_t virtual_address,
                              std::uint32_t size,
                              AccessType access_type) const noexcept {
        Translation result;
        result.virtual_address = virtual_address;
        result.size = size;
        result.pid = pid();
        result.page_offset = virtual_address & kPageOffsetMask;
        result.fault_address = virtual_address;

        if (!configured_) {
            result.cause = ExceptionCause::ConfigurationError;
            return result;
        }
        if (size == 0u) {
            result.cause = ExceptionCause::InvalidControlState;
            return result;
        }

        const std::uint64_t end = static_cast<std::uint64_t>(virtual_address) +
                                  static_cast<std::uint64_t>(size) - 1u;
        if (end > 0xFFFFFFFFull) {
            result.cause = ExceptionCause::BadVirtualAddress;
            return result;
        }

        const std::uint32_t first_page = virtual_address & ~kPageOffsetMask;
        const std::uint32_t last_page = static_cast<std::uint32_t>(end) & ~kPageOffsetMask;
        result.crossed_page = first_page != last_page;

        std::uint32_t previous_physical_page = 0u;
        bool have_previous = false;
        bool first = true;

        for (std::uint32_t page = first_page;; page += kPageSize) {
            PageResolution resolution = resolvePage(page, access_type);
            if (!resolution.valid) {
                result.cause = resolution.cause;
                result.fault_address =
                    page == first_page ? virtual_address : page;
                result.fault_way = resolution.way;
                result.physical_address = 0u;
                result.vpn = 0u;
                result.pfn = 0u;
                return result;
            }

            if (first) {
                result.vpn = (page >> kPageShift) & kVirtualPageNumberMask;
                result.pfn = resolution.physical_page >> kPageShift;
                result.physical_address =
                    resolution.physical_page | (virtual_address & kPageOffsetMask);
                result.cacheable = resolution.entry.cacheable;
                result.bypassed = resolution.bypassed;
                first = false;
                if (result.crossed_page && !config_.check_cross_page) {
                    result.valid = true;
                    result.ok = true;
                    return result;
                }
            } else if (config_.require_contiguous_cross_page) {
                if (have_previous &&
                    previous_physical_page + kPageSize != resolution.physical_page) {
                    result.cause = ExceptionCause::CrossPageViolation;
                    result.fault_address = page;
                    result.fault_way = resolution.way;
                    result.physical_address = 0u;
                    result.vpn = 0u;
                    result.pfn = 0u;
                    return result;
                }
            } else if (result.bypassed != resolution.bypassed) {
                result.cause = ExceptionCause::CrossPageViolation;
                result.fault_address = page;
                result.fault_way = resolution.way;
                result.physical_address = 0u;
                result.vpn = 0u;
                result.pfn = 0u;
                return result;
            }

            previous_physical_page = resolution.physical_page;
            have_previous = true;

            if (page == last_page) {
                break;
            }
            if (page > last_page - kPageSize) {
                break;
            }
        }

        result.valid = true;
        result.ok = true;
        result.cause = ExceptionCause::None;
        return result;
    }

    void recordFault(ExceptionCause cause,
                      std::uint32_t address,
                      std::uint32_t request_address,
                      std::uint32_t size,
                      AccessType access_type,
                      std::uint8_t fault_way) noexcept {
        if (cause == ExceptionCause::TlbMiss && exception_in_progress_) {
            cause = ExceptionCause::DoubleTlbMiss;
        }

        const std::uint32_t previous_occurrences = exception_.occurrences;
        exception_.latched = true;
        exception_.cause = cause;
        exception_.nios_cause = niosCause(cause, access_type);
        exception_.address = address;
        exception_.request_address = request_address;
        exception_.fault_page = address & ~kPageOffsetMask;
        exception_.size = size;
        exception_.pid = pid();
        exception_.access = access_type;
        exception_.way = fault_way;
        exception_.data_access = access_type != AccessType::Execute;
        exception_.permission_violation = cause == ExceptionCause::TlbPermission;
        exception_.bad_address =
            cause == ExceptionCause::SupervisorOnlyInstructionAddress ||
            cause == ExceptionCause::SupervisorOnlyDataAddress ||
            cause == ExceptionCause::BadVirtualAddress;
        exception_.double_miss = cause == ExceptionCause::DoubleTlbMiss;
        exception_.cross_page = cause == ExceptionCause::CrossPageViolation;
        exception_.alias_conflict = cause == ExceptionCause::AliasConflict;
        exception_.occurrences = previous_occurrences + 1u;

        std::uint32_t flags = 0u;
        if (exception_.data_access) {
            flags |= detail::kTlbMiscData;
        }
        if (exception_.permission_violation) {
            flags |= detail::kTlbMiscPermission;
        }
        if (exception_.bad_address) {
            flags |= detail::kTlbMiscBad;
        }
        if (exception_.double_miss) {
            flags |= detail::kTlbMiscDouble;
        }

        tlbmisc_ = (tlbmisc_ & ~detail::kTlbMiscExceptionMask) | flags;
        exception_in_progress_ = true;
    }

    static int niosCause(ExceptionCause cause, AccessType access_type) noexcept {
        switch (cause) {
        case ExceptionCause::SupervisorOnlyInstructionAddress:
            return 9;
        case ExceptionCause::SupervisorOnlyInstruction:
            return 10;
        case ExceptionCause::SupervisorOnlyDataAddress:
            return 11;
        case ExceptionCause::TlbMiss:
        case ExceptionCause::DoubleTlbMiss:
            return 12;
        case ExceptionCause::TlbPermission:
            switch (access_type) {
            case AccessType::Execute:
                return 13;
            case AccessType::Read:
                return 14;
            case AccessType::Write:
                return 15;
            }
            return -1;
        case ExceptionCause::None:
        case ExceptionCause::AliasConflict:
        case ExceptionCause::CrossPageViolation:
        case ExceptionCause::InvalidControlState:
        case ExceptionCause::ConfigurationError:
        case ExceptionCause::BadVirtualAddress:
            return -1;
        }
        return -1;
    }

    Config config_{};
    std::uint16_t sets_ = 16u;
    std::array<TlbEntry, kMaxTlbEntries> entries_{};
    std::array<bool, kMaxTlbEntries> occupied_{};
    std::uint32_t pteaddr_ = 0u;
    std::uint32_t tlbacc_ = 0u;
    std::uint32_t tlbmisc_ = 0u;
    Privilege privilege_ = Privilege::Supervisor;
    ExceptionState exception_;
    bool exception_in_progress_ = false;
    bool configured_ = true;
};

using TlbEngine = TlbIsolationEngine;
using TlbIsolation = TlbIsolationEngine;
using Nios2TlbIsolationEngine = TlbIsolationEngine;

inline const char* causeName(ExceptionCause cause) noexcept {
    return TlbIsolationEngine::causeName(cause);
}

inline const char* toString(ExceptionCause cause) noexcept {
    return TlbIsolationEngine::causeName(cause);
}

namespace mmu {

using Register = ::nios2::Register;
using AccessType = ::nios2::AccessType;
using Access = ::nios2::Access;
using Privilege = ::nios2::Privilege;
using Mode = ::nios2::Mode;
using ExceptionCause = ::nios2::ExceptionCause;
using Cause = ::nios2::Cause;
using ExceptionState = ::nios2::ExceptionState;
using Translation = ::nios2::Translation;
using Config = ::nios2::Config;
using TlbEntry = ::nios2::TlbEntry;
using Snapshot = ::nios2::Snapshot;
using TlbIsolationEngine = ::nios2::TlbIsolationEngine;
using TlbEngine = ::nios2::TlbEngine;
using TlbIsolation = ::nios2::TlbIsolation;

}

}
