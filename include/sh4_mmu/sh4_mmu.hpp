#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace sh4mmu {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;

constexpr u32 KERNEL_ADDRESS_BASE = 0x80000000u;
constexpr u32 STORE_QUEUE_BASE = 0xE0000000u;
constexpr u32 STORE_QUEUE_END = 0xE3FFFFFFu;
constexpr std::size_t UTLB_CAPACITY = 64;
constexpr std::size_t ITLB_CAPACITY = 4;
constexpr std::size_t STORE_QUEUE_BURST_BYTES = 32;

constexpr u32 MMUCR_AT = 1u << 0;
constexpr u32 MMUCR_SV = 1u << 1;
constexpr u32 MMUCR_TI = 1u << 2;
constexpr u32 MMUCR_SQMD = 1u << 9;
constexpr u32 SR_MD = 1u << 30;

constexpr u32 PTEH_VPN_MASK = 0xFFFFFC00u;
constexpr u32 PTEH_ASID_MASK = 0x000000FFu;

constexpr u32 PTEL_V = 1u << 0;
constexpr u32 PTEL_SZ0 = 1u << 1;
constexpr u32 PTEL_SZ1 = 1u << 2;
constexpr u32 PTEL_PR0 = 1u << 3;
constexpr u32 PTEL_PR1 = 1u << 4;
constexpr u32 PTEL_SH = 1u << 5;
constexpr u32 PTEL_C = 1u << 6;
constexpr u32 PTEL_WT = 1u << 7;
constexpr u32 PTEL_D = 1u << 8;
constexpr u32 PTEL_PPN_MASK = 0xFFFFFC00u;
constexpr u32 PTEL_PR_MASK = 0x00000018u;

constexpr u32 QACR_AREA_SHIFT = 2;
constexpr u32 QACR_AREA_MASK = 0x0000001Cu;

enum class PageSizeCode : u8 {
    FourKiloByte = 0,
    OneKiloByte = 1,
    SixtyFourKiloByte = 2,
    OneMegaByte = 3,
};

enum class Privilege : u8 {
    User = 0,
    Supervisor = 1,
};

enum class AccessKind : u8 {
    Read,
    Write,
    InstructionFetch,
    StoreQueueFlush,
};

enum class TlbBank : u8 {
    Unified,
    Instruction,
};

enum class FaultCode : u8 {
    None,
    TlbMiss,
    TlbMultiHit,
    InvalidTlbEntry,
    KernelAddressViolation,
    PermissionDenied,
    InitialWriteFault,
    StoreQueuePrivilegeViolation,
    StoreQueueProtectionViolation,
    PhysicalMemoryFault,
    InvalidAccess,
    TransactionRolledBack,
};

const char* fault_code_name(FaultCode code) noexcept;

struct Fault {
    FaultCode code = FaultCode::None;
    u32 address = 0;
    u32 size = 0;
    u32 physical_address = 0;
    int tlb_index = -1;
    std::vector<int> tlb_indices;
    std::string message;

    bool ok() const noexcept { return code == FaultCode::None; }
};

struct TlbEntry {
    u32 pteh = 0;
    u32 ptel = 0;
    u64 sequence = 0;
};

struct Translation {
    bool ok = false;
    Fault fault;
    u32 virtual_address = 0;
    u32 physical_address = 0;
    PageSizeCode page_size = PageSizeCode::FourKiloByte;
    int entry_index = -1;
    TlbEntry entry;
    int match_count = 0;
    std::vector<int> match_indices;
};

struct ReadOutcome {
    bool ok = false;
    Fault fault;
    std::vector<u8> data;
    Translation translation;
};

struct WriteOutcome {
    bool ok = false;
    Fault fault;
    std::size_t bytes = 0;
    std::vector<Translation> segments;
};

struct PrefetchOutcome {
    bool ok = false;
    Fault fault;
    u32 sq_address = 0;
    u32 physical_target = 0;
    int queue_index = -1;
    std::size_t bytes = 0;
    std::vector<int> match_indices;
};

struct ProtectedRange {
    u32 begin = 0;
    u32 end = 0;
};

class IPhysicalMemory {
public:
    virtual ~IPhysicalMemory() = default;

    virtual bool read_physical(u32 address, void* destination, std::size_t length, Fault* fault = nullptr) = 0;
    virtual bool write_physical(u32 address, const void* source, std::size_t length, Fault* fault = nullptr) = 0;
};

class FlatPhysicalMemory final : public IPhysicalMemory {
public:
    FlatPhysicalMemory(u32 base_address, std::size_t size);

    u32 base_address() const noexcept { return base_; }
    std::size_t size() const noexcept { return bytes_.size(); }
    bool contains(u32 address, std::size_t length) const noexcept;
    u8* data() noexcept { return bytes_.data(); }
    const u8* data() const noexcept { return bytes_.data(); }

    bool read_physical(u32 address, void* destination, std::size_t length, Fault* fault = nullptr) override;
    bool write_physical(u32 address, const void* source, std::size_t length, Fault* fault = nullptr) override;

private:
    u32 base_;
    std::vector<u8> bytes_;
};

class QacrRegister {
public:
    void write_raw(u32 value) noexcept { raw_ = value & QACR_AREA_MASK; }
    u32 raw() const noexcept { return raw_; }

    u8 area_code() const noexcept { return static_cast<u8>((raw_ >> QACR_AREA_SHIFT) & 0x7u); }
    u32 physical_area_base() const noexcept { return static_cast<u32>(area_code()) << 29; }
    void map_physical_area(u32 physical_address) noexcept {
        write_raw((physical_address >> 29) << QACR_AREA_SHIFT);
    }

private:
    u32 raw_ = 0;
};

constexpr u32 page_size_bytes(PageSizeCode code) noexcept {
    switch (code) {
    case PageSizeCode::OneKiloByte:
        return 1024u;
    case PageSizeCode::FourKiloByte:
        return 4096u;
    case PageSizeCode::SixtyFourKiloByte:
        return 64u * 1024u;
    case PageSizeCode::OneMegaByte:
        return 1024u * 1024u;
    }
    return 0;
}

constexpr u32 page_base_mask(PageSizeCode code) noexcept {
    return static_cast<u32>(0xFFFFFFFFu ^ (page_size_bytes(code) - 1u));
}

constexpr PageSizeCode page_size_code_from_ptel(u32 ptel) noexcept {
    return static_cast<PageSizeCode>((ptel >> 1) & 0x3u);
}

constexpr u32 pteh_for_virtual_address(u32 virtual_address, u8 asid) noexcept {
    return (virtual_address & PTEH_VPN_MASK) | static_cast<u32>(asid);
}

inline u32 make_ptel(u32 physical_base, PageSizeCode page_size, u8 protection,
                     bool shared = false, bool cacheable = true, bool write_through = false,
                     bool dirty = true, bool valid = true) noexcept {
    u32 value = physical_base & PTEL_PPN_MASK;
    value |= static_cast<u32>(page_size) << 1;
    value |= (static_cast<u32>(protection) & 0x3u) << 3;
    if (shared) value |= PTEL_SH;
    if (cacheable) value |= PTEL_C;
    if (write_through) value |= PTEL_WT;
    if (dirty) value |= PTEL_D;
    if (valid) value |= PTEL_V;
    return value;
}

constexpr bool is_store_queue_address(u32 address) noexcept {
    return address >= STORE_QUEUE_BASE && address <= STORE_QUEUE_END;
}

bool is_store_queue_range(u32 address, std::size_t length) noexcept;

class MmuEngine {
public:
    explicit MmuEngine(IPhysicalMemory* memory = nullptr) noexcept;

    void set_memory(IPhysicalMemory* memory) noexcept;
    IPhysicalMemory* memory() const noexcept { return memory_; }

    u32 mmucr() const noexcept { return mmucr_; }
    void write_mmucr(u32 value);
    u32 status_register() const noexcept { return status_register_; }
    void write_status_register(u32 value) noexcept { status_register_ = value; }
    bool supervisor_mode() const noexcept { return (status_register_ & SR_MD) != 0; }
    Privilege current_privilege() const noexcept {
        return supervisor_mode() ? Privilege::Supervisor : Privilege::User;
    }
    void set_supervisor_mode(bool enabled) noexcept {
        if (enabled) {
            status_register_ |= SR_MD;
        } else {
            status_register_ &= ~SR_MD;
        }
    }
    bool at_enabled() const noexcept { return (mmucr_ & MMUCR_AT) != 0; }
    bool sv_enabled() const noexcept { return (mmucr_ & MMUCR_SV) != 0; }
    bool sqmd_enabled() const noexcept { return (mmucr_ & MMUCR_SQMD) != 0; }
    void set_at(bool enabled) noexcept { set_control_bit(MMUCR_AT, enabled); }
    void set_sv(bool enabled) noexcept { set_control_bit(MMUCR_SV, enabled); }
    void set_sqmd(bool enabled) noexcept { set_control_bit(MMUCR_SQMD, enabled); }
    void invalidate_utlb();
    void invalidate_itlb();
    void invalidate_all_tlb();

    u32 pteh() const noexcept { return pteh_; }
    void set_pteh(u32 value) noexcept { pteh_ = value; }
    u8 current_asid() const noexcept { return static_cast<u8>(pteh_ & PTEH_ASID_MASK); }
    void set_asid(u8 asid) noexcept { pteh_ = (pteh_ & PTEH_VPN_MASK) | asid; }

    u32 ptel() const noexcept { return ptel_; }
    void set_ptel(u32 value) noexcept { ptel_ = value; }
    size_t load_current_registers_to_utlb();

    u32 qacr_raw(int index) const;
    void write_qacr(int index, u32 value);
    QacrRegister& qacr(int index) { return qacr_[qacr_index(index)]; }
    const QacrRegister& qacr(int index) const { return qacr_[qacr_index(index)]; }

    size_t add_utlb(u32 pteh_value, u32 ptel_value);
    size_t add_itlb(u32 pteh_value, u32 ptel_value);
    std::size_t utlb_capacity() const noexcept { return UTLB_CAPACITY; }
    std::size_t itlb_capacity() const noexcept { return ITLB_CAPACITY; }
    TlbEntry& utlb_entry(std::size_t index) { return utlb_[index]; }
    const TlbEntry& utlb_entry(std::size_t index) const { return utlb_[index]; }
    TlbEntry& itlb_entry(std::size_t index) { return itlb_[index]; }
    const TlbEntry& itlb_entry(std::size_t index) const { return itlb_[index]; }

    void add_protected_physical_range(u32 begin, u32 end);
    void clear_protected_physical_ranges() noexcept { protected_ranges_.clear(); }
    bool is_protected_physical(u32 address, std::size_t length) const;

    Translation translate_data(u32 virtual_address, Privilege privilege = Privilege::User,
                              u8 asid = 0) const;
    Translation translate_instruction(u32 virtual_address, Privilege privilege = Privilege::User,
                                     u8 asid = 0) const;
    Translation translate(u32 virtual_address, AccessKind kind, Privilege privilege,
                          u8 asid, TlbBank bank) const;

    ReadOutcome read(u32 virtual_address, std::size_t size,
                     Privilege privilege = Privilege::User, u8 asid = 0);
    WriteOutcome write(u32 virtual_address, const void* data, std::size_t size,
                       Privilege privilege = Privilege::User, u8 asid = 0);
    ReadOutcome fetch(u32 virtual_address, std::size_t size = 2,
                      Privilege privilege = Privilege::User, u8 asid = 0);

    WriteOutcome write_store_queue(u32 sq_address, const void* data, std::size_t size,
                                  Privilege privilege = Privilege::User, u8 asid = 0);
    PrefetchOutcome execute_pref(u32 sq_address, Privilege privilege = Privilege::User,
                                 u8 asid = 0, const u8* burst32 = nullptr);

    std::array<u8, STORE_QUEUE_BURST_BYTES> queue_bytes(int queue_index) const;
    bool queue_dirty(int queue_index) const;
    void clear_store_queues() noexcept;

private:
    struct Segment {
        u32 virtual_address;
        u32 physical_address;
        std::size_t length;
        int entry_index;
        PageSizeCode page_size;
    };

    struct StoreQueue {
        std::array<u8, STORE_QUEUE_BURST_BYTES> bytes{};
        bool dirty = false;
    };

    void set_control_bit(u32 mask, bool enabled) noexcept;
    static int qacr_index(int index);
    static int queue_index_for_address(u32 address) noexcept;

    Fault make_fault(FaultCode code, u32 address, const std::string& message) const;
    Fault make_fault(FaultCode code, u32 address, u32 size, const std::string& message) const;

    bool check_virtual_range(u32 address, std::size_t length, Privilege privilege, Fault& fault) const;
    Translation lookup_translation(u32 virtual_address, AccessKind kind, Privilege privilege,
                                  u8 asid, TlbBank bank) const;
    bool authorize_entry(const TlbEntry& entry, AccessKind kind, Privilege privilege,
                          u32 address, Fault& fault) const;
    bool check_protected_range(u32 physical_address, std::size_t length, Fault& fault) const;

    ReadOutcome read_with_bank(u32 virtual_address, std::size_t size, AccessKind kind,
                               TlbBank bank, Privilege privilege, u8 asid);
    WriteOutcome write_normal(u32 virtual_address, const u8* data, std::size_t size,
                              Privilege privilege, u8 asid);

    u32 mmucr_ = 0;
    u32 status_register_ = 0;
    u32 pteh_ = 0;
    u32 ptel_ = 0;

    std::array<TlbEntry, UTLB_CAPACITY> utlb_{};
    std::array<TlbEntry, ITLB_CAPACITY> itlb_{};
    std::size_t utlb_replace_index_ = 0;
    std::size_t itlb_replace_index_ = 0;
    u64 next_sequence_ = 1;

    std::array<QacrRegister, 2> qacr_{};
    std::vector<ProtectedRange> protected_ranges_;
    std::array<StoreQueue, 2> store_queues_{};

    IPhysicalMemory* memory_;
};

} // namespace sh4mmu
