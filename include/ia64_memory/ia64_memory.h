#ifndef IA64_MEMORY_IA64_MEMORY_H
#define IA64_MEMORY_IA64_MEMORY_H

#include <cstddef>
#include <cstdint>
#include <array>
#include <string>
#include <vector>

namespace ia64mem {

inline constexpr std::uint8_t kRegionCount = 8;
inline constexpr std::uint8_t kPkrCount = 16;
inline constexpr std::uint8_t kMaxPrivilege = 3;
inline constexpr std::uint8_t kGateAccessRights = 7;
inline constexpr std::uint32_t kRidMask = 0x00FFFFFFu;
inline constexpr std::uint32_t kProtectionKeyMask = 0x00FFFFFFu;
inline constexpr std::uint64_t kLow61Mask = (std::uint64_t{1} << 61) - 1;
inline constexpr std::uint32_t kGlobalHighMask = (std::uint32_t{1} << 21) - 1;
inline constexpr std::uint8_t kMinimumPageShift = 12;
inline constexpr std::uint8_t kMaximumPageShift = 28;

enum class AccessType : std::uint8_t {
    Read = 0,
    Write = 1,
    Execute = 2,
};

const char* access_type_name(AccessType type) noexcept;

enum class VhptFormat : std::uint8_t {
    Short = 0,
    Long = 1,
};

const char* vhpt_format_name(VhptFormat format) noexcept;

enum class FaultCode : std::uint16_t {
    None = 0,
    AddressWrap,
    InvalidPageSize,
    InvalidPrivilegeLevel,
    InvalidRegionId,
    InvalidProtectionKey,
    InvalidAccessRights,
    InvalidRequest,
    TlbMissWithoutVhpt,
    VhptDisabled,
    VhptNotFound,
    VhptMalformed,
    TlbEntryInvalid,
    PageNotPresent,
    PrivilegeDenied,
    AccessRightDenied,
    KeyMissing,
    KeyConflict,
    KeyReadDenied,
    KeyWriteDenied,
    KeyExecuteDenied,
    EpcNotGate,
    EpcPrivilegeCheckFailed,
    EpcDemotion,
    SpeculativeEpc,
    GateRangeCrossPage,
    FrameAlias,
    MemoryBounds,
    MemoryBackendFailure,
};

const char* fault_code_name(FaultCode code) noexcept;
std::string fault_description(FaultCode code, const std::string& detail = {});

struct FaultInfo {
    FaultCode code = FaultCode::None;
    std::string message;
    std::uint64_t address = 0;
    std::uint8_t region = 0;
    std::size_t page_index = 0;
    std::uint32_t protection_key = 0;
    int pkr_index = -1;

    bool ok() const noexcept { return code == FaultCode::None; }
};

// 85-bit global address: 24-bit RID followed by the low 61 bits of a VA.
class GlobalAddress {
public:
    constexpr GlobalAddress() noexcept : low_(0), high_(0) {}
    constexpr GlobalAddress(std::uint64_t low64, std::uint32_t high21) noexcept
        : low_(low64), high_(high21 & kGlobalHighMask) {}

    static GlobalAddress from_region(std::uint32_t rid, std::uint64_t low61) noexcept;

    std::uint64_t low() const noexcept { return low_; }
    std::uint32_t high() const noexcept { return high_; }
    std::string to_hex() const;

    bool operator==(const GlobalAddress& other) const noexcept {
        return low_ == other.low_ && high_ == other.high_;
    }
    bool operator!=(const GlobalAddress& other) const noexcept {
        return !(*this == other);
    }

private:
    std::uint64_t low_;
    std::uint32_t high_;
};

bool is_supported_page_shift(std::uint8_t shift) noexcept;
bool is_supported_page_size(std::uint64_t size_bytes) noexcept;
std::uint64_t page_size_from_shift(std::uint8_t shift) noexcept;
std::uint8_t region_index_of(std::uint64_t virtual_address) noexcept;
std::uint64_t low61_of(std::uint64_t virtual_address) noexcept;
std::uint64_t page_base_of(std::uint64_t virtual_address, std::uint8_t page_shift) noexcept;
bool checked_range_end(std::uint64_t address, std::size_t length,
                       std::uint64_t& exclusive_end) noexcept;

struct RegionRegister {
    std::uint32_t rid = 0;       // 24-bit Region ID
    std::uint8_t ps_shift = 12;  // Preferred page size: 1u << ps_shift
    bool vhpt_enabled = false;   // VE
};

RegionRegister make_region_register(std::uint32_t rid,
                                    std::uint64_t preferred_page_size_bytes = 4096,
                                    bool vhpt_enabled = false);
bool valid_region_register(const RegionRegister& rr) noexcept;

struct ProtectionKeyRegister {
    bool valid = false;                 // v
    std::uint32_t key = 0;              // 24-bit key
    bool read_disabled = false;         // rd
    bool write_disabled = false;        // wd
    bool execute_disabled = false;      // xd
};

bool valid_protection_key_register(const ProtectionKeyRegister& pkr) noexcept;

struct ProcessorStatus {
    std::uint8_t cpl = kMaxPrivilege;  // 0 is most privileged, 3 least
    bool protection_keys_enabled = false;  // PSR.pk
    bool speculative = false;
};

struct TlbEntry {
    bool valid = false;
    std::uint8_t region = 0;
    std::uint32_t rid = 0;
    std::uint64_t virtual_base = 0;
    std::uint8_t page_shift = 12;
    std::uint64_t physical_base = 0;

    bool present = true;        // P
    bool accessed = false;      // A
    bool dirty = false;         // D
    std::uint8_t pl = kMaxPrivilege;  // 2-bit privilege level
    std::uint8_t access_rights = 0;   // 3-bit AR
    std::uint32_t protection_key = 0;  // 24-bit
};

bool valid_tlb_entry(const TlbEntry& entry) noexcept;

enum class AliasPolicy : std::uint8_t {
    Disabled = 0,
    CrossRegion = 1,
    AnyDistinctMapping = 2,
};

struct VhptEntry {
    VhptFormat format = VhptFormat::Short;
    std::uint8_t region = 0;
    std::uint32_t rid = 0;
    std::uint64_t virtual_base = 0;
    TlbEntry translation{};
    std::array<std::uint64_t, 2> raw_words{0, 0};
};

std::uint64_t encode_short_vhpt_word(const TlbEntry& entry) noexcept;
bool decode_short_vhpt_word(std::uint64_t word, std::uint64_t virtual_base,
                            std::uint32_t rid, std::uint8_t region,
                            TlbEntry& output);
std::array<std::uint64_t, 2> encode_long_vhpt(const TlbEntry& entry) noexcept;
bool decode_long_vhpt(std::uint64_t word0, std::uint64_t word1,
                      std::uint64_t virtual_base, std::uint32_t rid,
                      std::uint8_t region, TlbEntry& output);

class Tlb {
public:
    void insert(const TlbEntry& entry);
    bool erase(std::uint64_t virtual_base, std::uint8_t page_shift);
    void clear() noexcept;
    std::size_t size() const noexcept { return entries_.size(); }
    bool empty() const noexcept { return entries_.empty(); }
    const std::vector<TlbEntry>& entries() const noexcept { return entries_; }
    TlbEntry* find(std::uint64_t virtual_address, std::uint32_t rid);
    const TlbEntry* find(std::uint64_t virtual_address, std::uint32_t rid) const;

private:
    std::vector<TlbEntry> entries_;
};

class VhptTable {
public:
    void insert(const VhptEntry& entry);
    void clear() noexcept;
    std::size_t size() const noexcept { return entries_.size(); }
    const std::vector<VhptEntry>& entries() const noexcept { return entries_; }
    const VhptEntry* find(std::uint64_t virtual_address, std::uint32_t rid) const;

private:
    std::vector<VhptEntry> entries_;
};

class MemoryBackend {
public:
    virtual ~MemoryBackend() = default;
    virtual bool read_physical(std::uint64_t physical_address, void* destination,
                               std::size_t length) = 0;
    virtual bool write_physical(std::uint64_t physical_address,
                                const void* source, std::size_t length) = 0;
};

class VectorMemory final : public MemoryBackend {
public:
    explicit VectorMemory(std::size_t size_bytes);

    std::size_t size() const noexcept { return storage_.size(); }
    std::uint8_t* data() noexcept { return storage_.data(); }
    const std::uint8_t* data() const noexcept { return storage_.data(); }

    bool read_physical(std::uint64_t physical_address, void* destination,
                        std::size_t length) override;
    bool write_physical(std::uint64_t physical_address, const void* source,
                        std::size_t length) override;

private:
    std::vector<std::uint8_t> storage_;
};

struct AccessRequest {
    std::uint64_t address = 0;
    std::size_t size = 1;
    AccessType type = AccessType::Read;
};

struct AccessPlanPage {
    std::uint64_t request_address = 0;
    std::uint64_t page_virtual_base = 0;
    std::uint64_t page_size = 0;
    std::uint8_t page_shift = 12;
    std::uint8_t region = 0;
    std::uint32_t rid = 0;
    GlobalAddress global_address{};
    std::uint64_t physical_base = 0;
    std::uint64_t physical_address = 0;
    std::size_t offset_in_page = 0;
    std::size_t byte_count = 0;
    AccessType access_type = AccessType::Read;
    bool resolved_from_tlb = false;
    VhptFormat vhpt_format = VhptFormat::Short;
    int pkr_index = -1;
    TlbEntry entry{};
};

struct AccessResult {
    bool ok = false;
    FaultInfo fault;
    std::vector<AccessPlanPage> pages;
    std::size_t bytes_transferred = 0;
};

struct EpcRequest {
    std::uint64_t gate_address = 0;
    std::uint8_t target_pl = 0;
    bool speculative = false;
    std::size_t gate_length = 1;
};

struct EpcResult {
    bool ok = false;
    FaultInfo fault;
    std::uint8_t previous_cpl = kMaxPrivilege;
    std::uint8_t cpl = kMaxPrivilege;
    AccessPlanPage gate{};
};

class ProtectionUnit {
public:
    ProtectionUnit();
    explicit ProtectionUnit(std::size_t ram_size_bytes);
    explicit ProtectionUnit(MemoryBackend& backend);

    std::array<RegionRegister, kRegionCount>& regions() noexcept { return regions_; }
    const std::array<RegionRegister, kRegionCount>& regions() const noexcept { return regions_; }
    std::array<ProtectionKeyRegister, kPkrCount>& protection_keys() noexcept { return pkr_; }
    const std::array<ProtectionKeyRegister, kPkrCount>& protection_keys() const noexcept {
        return pkr_;
    }
    ProcessorStatus& processor_status() noexcept { return psr_; }
    const ProcessorStatus& processor_status() const noexcept { return psr_; }
    Tlb& tlb() noexcept { return tlb_; }
    const Tlb& tlb() const noexcept { return tlb_; }
    VhptTable& vhpt() noexcept { return vhpt_; }
    const VhptTable& vhpt() const noexcept { return vhpt_; }

    void attach_memory(MemoryBackend& backend) noexcept { backend_ = &backend; }
    void set_alias_policy(AliasPolicy policy) noexcept { alias_policy_ = policy; }
    AliasPolicy alias_policy() const noexcept { return alias_policy_; }

    bool set_cpl(std::uint8_t cpl) noexcept;
    void set_protection_keys_enabled(bool enabled) noexcept { psr_.protection_keys_enabled = enabled; }
    void set_speculative(bool speculative) noexcept { psr_.speculative = speculative; }

    void add_tlb_entry(const TlbEntry& entry) { tlb_.insert(entry); }
    void add_vhpt_entry(const VhptEntry& entry) { vhpt_.insert(entry); }
    void clear_translation_state() noexcept;

    // Validates and plans an access without touching A/D, CPL, TLB or memory.
    AccessResult authorize(const AccessRequest& request) const;
    AccessResult authorize(std::uint64_t address, std::size_t size,
                           AccessType type = AccessType::Read) const;

    // Mediated data access. All protection checks complete before any commit or I/O.
    AccessResult read(std::uint64_t address, void* destination, std::size_t size);
    AccessResult write(std::uint64_t address, const void* source, std::size_t size);
    AccessResult fetch(std::uint64_t address);

    // Controlled EPC privilege elevation through an AR=7 gate page.
    EpcResult epc_enter(const EpcRequest& request);
    EpcResult epc_enter(std::uint64_t gate_address, std::uint8_t target_pl,
                        bool speculative = false, std::size_t gate_length = 1);

    // Controlled return path for a host simulation after EPC execution.
    bool return_to_privilege(std::uint8_t cpl) noexcept;

private:
    struct ResolvedPage {
        TlbEntry entry;
        bool from_tlb = false;
        VhptFormat vhpt_format = VhptFormat::Short;
    };

    FaultInfo make_fault(FaultCode code, std::uint64_t address, std::uint8_t region,
                         std::size_t page_index = 0, const std::string& detail = {}) const;
    AccessResult plan_access(const AccessRequest& request, bool gate_only = false,
                             std::uint8_t epc_target = 0, bool epc_speculative = false) const;
    bool resolve_page(std::uint64_t address, std::uint8_t region,
                       const RegionRegister& rr, ResolvedPage& resolved,
                       FaultInfo& fault) const;
    bool check_page_protection(const TlbEntry& entry, AccessType type,
                                const RegionRegister& rr, FaultInfo& fault) const;
    bool check_pkr(const TlbEntry& entry, AccessType type, int& pkr_index,
                   FaultInfo& fault) const;
    bool check_gate(const TlbEntry& entry, std::uint64_t address, std::uint8_t region,
                    FaultInfo& fault) const;
    bool check_frame_alias(const AccessPlanPage& candidate,
                           const std::vector<AccessPlanPage>& planned) const;
    void commit_metadata(const AccessResult& result, AccessType type);
    bool transfer_data(const AccessResult& result, const void* buffer, bool is_write,
                        FaultInfo& fault) const;
    void initialize_defaults();

    std::array<RegionRegister, kRegionCount> regions_{};
    std::array<ProtectionKeyRegister, kPkrCount> pkr_{};
    ProcessorStatus psr_{};
    Tlb tlb_;
    VhptTable vhpt_;
    VectorMemory owned_memory_;
    MemoryBackend* backend_;
    AliasPolicy alias_policy_ = AliasPolicy::CrossRegion;
};

}  // namespace ia64mem

#endif  // IA64_MEMORY_IA64_MEMORY_H
