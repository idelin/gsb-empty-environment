#ifndef ITS_GUARD_HPP
#define ITS_GUARD_HPP

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace its_guard {

inline constexpr std::uint32_t kInvalidTenant = 0xFFFFFFFFU;
inline constexpr std::uint32_t kNoCommandIndex = 0xFFFFFFFFU;
inline constexpr std::uint32_t kMinLpiIntId = 8192U;
inline constexpr std::uint64_t kDteIttAlignment = 256ULL;
inline constexpr std::uint64_t kPageSize = 4096ULL;
inline constexpr std::uint64_t kVptAlignment = 65536ULL;
inline constexpr std::uint64_t kMaxPhysicalAddress = 0x000FFFFFFFFFFFFFULL;
inline constexpr std::size_t kCommandBlockSize = 32U;
inline constexpr std::uint64_t kArchitectedIteSize = 12ULL;

using TenantId = std::uint32_t;
using DeviceId = std::uint32_t;
using EventId = std::uint32_t;
using CollectionId = std::uint16_t;
using VpeId = std::uint32_t;
using Address = std::uint64_t;

enum class Severity : std::uint8_t { Info, Warning, Error };

enum class Code : std::uint16_t {
    Ok = 0,
    MalformedCommand,
    UnsupportedCommand,
    BaserNotValid,
    BaserTypeMismatch,
    BaserInvalidPageSize,
    BaserInvalidEntrySize,
    BaserAlignment,
    BaserAddressOutOfRange,
    BaserTableInTenantMemory,
    DeviceNotAssigned,
    DeviceTenantConflict,
    DeviceTableDuplicate,
    DeviceSizeTooLarge,
    DeviceTableMissing,
    IttAlignment,
    IttAddressOutOfRange,
    IttOverlap,
    IttInTenantWritableMemory,
    EventIdOutOfRange,
    CollectionNotAssigned,
    CollectionTenantConflict,
    CollectionTargetConflict,
    CollectionTableDuplicate,
    RedistributorNotAllowed,
    LpiIdTooLow,
    LpiIdTooHigh,
    LpiOutsideQuota,
    TenantPolicyMissing,
    PintidOwnerConflict,
    MappingNotFound,
    MissingSyncBarrier,
    VpeNotAssigned,
    VpeTenantConflict,
    VptAlignment,
    VptOverlap,
    VpropBaserInvalid,
    PendingTableAlignment,
    PendingTableOutOfBounds,
    InternalError
};

enum class CommandKind : std::uint8_t {
    None,
    MovI,
    Int,
    Clear,
    Sync,
    MapD,
    MapC,
    MapTi,
    MapApi,
    Inv,
    InvAll,
    MovAll,
    Discard,
    VMovI,
    VSync,
    VMApp,
    VMapTi,
    VMapApi,
    VInv,
    VInvAll,
    Unknown
};

enum class TableType : std::uint8_t { Auto, None, Device, Vpe, Cpu, Collection, Unknown };

enum class DteEncoding : std::uint8_t { Auto, ArchitectedLowFields, HighValidPacked };

enum class MemoryKind : std::uint8_t {
    Unknown,
    HostPrivate,
    HypervisorTable,
    TenantWritable,
    TenantReadOnly,
    DeviceMmio
};

struct PhysicalInterval {
    Address begin = 0;
    Address end = 0;

    bool contains(Address address) const { return address >= begin && address < end; }
};

struct MemoryRange {
    Address base = 0;
    Address size = 0;
    TenantId tenant = kInvalidTenant;
    MemoryKind kind = MemoryKind::Unknown;
    std::string label;
};

class MemoryMap {
public:
    void add(const MemoryRange& range);
    const MemoryRange* find(Address address) const;
    bool intersects_tenant_writable(const PhysicalInterval& interval, TenantId tenant) const;

private:
    std::vector<MemoryRange> ranges_;
};

struct LpiQuota {
    std::uint32_t begin = kMinLpiIntId;
    std::uint32_t end = kMinLpiIntId;
};

struct TenantPolicy {
    TenantId id = kInvalidTenant;
    std::vector<LpiQuota> lpi_quotas;
    std::vector<std::uint32_t> redistributor_ids;
};

struct GuardOptions {
    std::uint32_t min_lpi_intid = kMinLpiIntId;
    std::uint32_t max_lpi_intid = 0x00FFFFFFU;
    std::uint32_t max_event_bits = 32U;
    std::uint64_t itt_entry_bytes = kArchitectedIteSize;
    std::uint64_t vpt_alignment = kVptAlignment;
    bool reject_unregistered_devices = true;
    bool reject_unregistered_collections = true;
    bool check_memory_ownership = true;
    bool require_sync_barrier = true;
    bool barrier_violation_is_error = false;
};

struct Finding {
    Severity severity = Severity::Error;
    Code code = Code::InternalError;
    std::string message;
    std::uint32_t index = kNoCommandIndex;
    Address address = 0;
    TenantId tenant = kInvalidTenant;
    DeviceId device_id = 0;
    EventId event_id = 0;
    std::uint32_t intid = 0;
};

class Report {
public:
    void add(Finding finding);
    void add(Severity severity, Code code, std::string message,
             std::uint32_t index = kNoCommandIndex, Address address = 0,
             TenantId tenant = kInvalidTenant, DeviceId device_id = 0,
             EventId event_id = 0, std::uint32_t intid = 0);
    void error(Code code, std::string message, std::uint32_t index = kNoCommandIndex,
               Address address = 0, TenantId tenant = kInvalidTenant,
               DeviceId device_id = 0, EventId event_id = 0, std::uint32_t intid = 0);
    void warning(Code code, std::string message, std::uint32_t index = kNoCommandIndex,
                 Address address = 0, TenantId tenant = kInvalidTenant,
                 DeviceId device_id = 0, EventId event_id = 0, std::uint32_t intid = 0);

    bool has_code(Code code) const;
    bool has_errors() const;
    bool has_warnings() const;
    bool accepted() const { return !has_errors(); }
    const std::vector<Finding>& findings() const { return findings_; }
    std::string to_string() const;

private:
    std::vector<Finding> findings_;
};

struct BaserInfo {
    std::uint32_t index = 0;
    std::uint64_t raw = 0;
    bool valid = false;
    TableType type = TableType::Unknown;
    std::uint32_t type_raw = 0;
    std::uint32_t entry_size_bytes = 0;
    std::uint32_t shareability = 0;
    std::uint32_t page_size_code = 0;
    std::uint64_t page_size = 0;
    std::uint32_t pages = 0;
    Address address = 0;
};

struct DeviceTableEntry {
    DeviceId device_id = 0;
    bool valid = false;
    std::uint32_t size = 0;
    Address itt_address = 0;
    TenantId tenant_id = kInvalidTenant;
    std::uint64_t raw_word = 0;
};

struct CollectionTableEntry {
    CollectionId collection_id = 0;
    bool valid = false;
    Address target_address = 0;
    TenantId tenant_id = kInvalidTenant;
    std::uint64_t raw_word = 0;
};

struct VpeTableEntry {
    VpeId vpe_id = 0;
    bool valid = false;
    TenantId tenant_id = kInvalidTenant;
    Address vpt_address = 0;
    std::uint64_t vpt_size_bytes = 0;
    std::uint32_t vpt_size_field = 0;
    Address rd_target = 0;
    Address vprop_address = 0;
    std::uint64_t raw_word = 0;
};

struct PendingTableInfo {
    Address address = 0;
    std::uint64_t byte_size = 0;
    std::uint64_t alignment = kVptAlignment;
    std::uint32_t first_intid = kMinLpiIntId;
    TenantId tenant = kInvalidTenant;
};

struct ItsCommand {
    CommandKind kind = CommandKind::None;
    TenantId tenant_id = kInvalidTenant;
    DeviceId device_id = 0;
    EventId event_id = 0;
    std::uint32_t size = 0;
    Address itt_address = 0;
    bool valid = true;
    CollectionId collection_id = 0;
    Address target_address = 0;
    std::uint32_t pintid = 0;
    std::uint32_t virtual_intid = 0;
    std::uint32_t doorbell_intid = 0;
    VpeId vpe_id = 0;
    Address vpt_address = 0;
    std::uint32_t vpt_size_field = 0;
    std::uint64_t vpt_size_bytes = 0;
    Address vprop_address = 0;
    std::array<std::uint64_t, 4> raw_words{};
};

struct CollectionAssignment {
    TenantId tenant = kInvalidTenant;
    Address target_address = 0;
};

const char* code_name(Code code);
const char* severity_name(Severity severity);
const char* command_kind_name(CommandKind kind);
CommandKind command_kind_from_opcode(std::uint8_t opcode);
std::uint8_t opcode_for_command(CommandKind kind);

BaserInfo decode_baser(std::uint32_t index, std::uint64_t raw);
DeviceTableEntry decode_device_entry(std::uint64_t word,
                                     DteEncoding encoding = DteEncoding::Auto);
CollectionTableEntry decode_collection_entry(std::uint64_t word);
VpeTableEntry decode_vpe_entry(std::uint64_t word);
ItsCommand decode_command_block(const std::array<std::uint64_t, 4>& words);
ItsCommand decode_command_bytes(const std::uint8_t* data, std::size_t length,
                                Report* report = nullptr);
std::array<std::uint64_t, 4> encode_command_block(const ItsCommand& command);

std::uint64_t event_id_count(std::uint32_t size);
bool event_id_in_range(EventId event_id, std::uint32_t size);
bool is_aligned(Address address, std::uint64_t alignment);
bool intervals_overlap(const PhysicalInterval& left, const PhysicalInterval& right);

class ItsGuard {
public:
    explicit ItsGuard(GuardOptions options = GuardOptions{});

    void set_memory_map(MemoryMap memory_map);
    void add_tenant(TenantPolicy policy);
    bool assign_device(TenantId tenant, DeviceId device);
    bool assign_collection(TenantId tenant, CollectionId collection,
                           Address target_address = 0);
    bool assign_vpe(TenantId tenant, VpeId vpe);

    Report audit_baser(std::uint32_t index, std::uint64_t raw,
                       TableType expected = TableType::Auto) const;
    Report audit_device_table(const std::vector<DeviceTableEntry>& entries) const;
    Report audit_collection_table(const std::vector<CollectionTableEntry>& entries) const;
    Report audit_vpe_table(const std::vector<VpeTableEntry>& entries) const;
    Report audit_device_table_image(const BaserInfo& baser,
                                    const std::uint8_t* data,
                                    std::size_t size) const;
    Report audit_collection_table_image(const BaserInfo& baser,
                                         const std::uint8_t* data,
                                         std::size_t size) const;
    Report audit_vpe_table_image(const BaserInfo& baser,
                                  const std::uint8_t* data,
                                  std::size_t size) const;
    Report audit_vpropbaser(std::uint64_t raw) const;
    Report audit_pending_table(const PendingTableInfo& table,
                               const std::vector<std::uint32_t>& intids) const;
    Report audit_commands(const std::vector<ItsCommand>& commands) const;
    Report audit_command_queue(const std::uint8_t* data, std::size_t bytes,
                               std::size_t entry_size = kCommandBlockSize) const;

    const GuardOptions& options() const { return options_; }

private:
    GuardOptions options_;
    MemoryMap memory_map_;
    std::map<TenantId, TenantPolicy> tenants_;
    std::map<DeviceId, TenantId> device_owners_;
    std::map<CollectionId, CollectionAssignment> collection_owners_;
    std::map<VpeId, TenantId> vpe_owners_;
};

} // namespace its_guard

#endif
