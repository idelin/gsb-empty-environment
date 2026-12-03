// SPDX-License-Identifier: MIT
//
// fdp/fdp.hpp - Embeddable C++17 NVMe 2.0 Flexible Data Placement (FDP)
// write-isolation simulation and device-level Write Amplification (WAF)
// evaluation library. Standard library only.
//
// The model mirrors the NVMe FDP abstractions:
//   * Placement Identifier (PID)  - host supplied on every write.
//   * Reclaim Unit Handle (RUH)   - PID -> RUH binding with an isolation
//                                    type (Initially Isolated / Persistently
//                                    Isolated).
//   * Reclaim Group (RG)          - domain in which RUs are allocated and
//                                    garbage collected.
//   * Reclaim Unit (RU)           - append-only erase unit holding blocks.
//
// Garbage collection selects, inside the same RG, the closed RU with the
// largest number of invalid blocks (tie: more occupied, then lowest RU id)
// and relocates its valid blocks. Persistently Isolated RUH data is always
// written back to that RUH's own isolation target RU lineage; Initially
// Isolated RUH data follows the NVMe semantics and may be merged into the
// group shared relocation target. Set FdpConfig::ii_shared_relocation = false
// to force strict per-RUH write-back for every handle (the strongest
// no-cross-stream-mixing policy exercised by the WAF comparison).

#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace fdp {

inline constexpr std::uint32_t kDefaultBlockSizeBytes = 4096U;
inline constexpr std::uint16_t kInvalidId = 0xFFFFU;
// Internal owner id for the per-Reclaim-Group shared Initially-Isolated GC
// relocation target (not a host-visible RUH).
inline constexpr std::uint16_t kSharedGcOwner = 0xFFFEU;

using Lba = std::uint64_t;
using BlockCount = std::uint64_t;
using ByteCount = std::uint64_t;
using PlacementId = std::uint16_t;
using RgId = std::uint16_t;
using RuId = std::uint16_t;
using RuhId = std::uint16_t;

// RUH isolation semantics (NVMe FDP RUH Type).
enum class Isolation : std::uint8_t {
    InitiallyIsolated = 1,  // Host writes are separated; GC copies may merge.
    PersistentlyIsolated = 2  // RUH identity is preserved across GC relocations.
};

// Lifecycle state of a Reclaim Unit.
enum class RuState : std::uint8_t {
    Free = 0,    // Erased and available for allocation.
    Active = 1,  // Open append target of a RUH / shared GC target.
    Closed = 2   // Full or explicitly sealed; eligible for GC.
};

// Modeled NVMe 2.0 I/O Management Send actions.
enum class IoMgmtAction : std::uint8_t {
    ReclaimUnitHandleUpdate = 1  // RUHU: explicit RUH -> new RU remap.
};

// Uniform result/error codes. Runtime write rejection is reported via
// WriteResult::status rather than exceptions.
enum class Status : int {
    Ok = 0,
    InvalidPlacementId,
    InvalidRuh,
    InvalidRg,
    InvalidRu,
    ConfigConflict,
    NoReclaimableRu,
    InternalLimit,
    NotSupported
};

const char* status_text(Status status) noexcept;
const char* isolation_text(Isolation isolation) noexcept;
const char* ru_state_text(RuState state) noexcept;
const char* io_mgmt_action_text(IoMgmtAction action) noexcept;

// One configured RUH and the PID that routes writes to it.
struct RuhSpec {
    RuhId ruh_id = 0;
    PlacementId pid = 0;
    RgId rg_id = 0;
    Isolation isolation = Isolation::PersistentlyIsolated;
    std::string label;
};

// Device topology and policy configuration.
struct FdpConfig {
    // Size of one logical block in bytes; all accounting is block based and
    // byte counters are derived as block_count * block_size_bytes.
    std::uint32_t block_size_bytes = kDefaultBlockSizeBytes;
    // Capacity of every RU in blocks.
    std::uint32_t ru_capacity_blocks = 64U;
    // Number of RUs per Reclaim Group (global RU ids are rg * rus_per_group
    // + local index).
    std::uint16_t rus_per_group = 8U;
    std::uint16_t group_count = 1U;
    // Configured RUH/PID bindings.
    std::vector<RuhSpec> ruhs;
    // true  -> NVMe-faithful semantics: Initially Isolated GC copies merge
    //          into a per-RG shared relocation RU.
    // false -> strict task policy: every GC copy returns to its own RUH target.
    bool ii_shared_relocation = true;
};

// Thrown by FdpDevice construction / configuration validation.
class FdpConfigError : public std::runtime_error {
public:
    FdpConfigError(Status status, std::string message)
        : std::runtime_error(std::move(message)), status_(status) {}
    Status status() const noexcept { return status_; }

private:
    Status status_;
};

// Physical location of one logical block.
struct PhysicalLocation {
    RgId rg_id = 0;
    RuId ru_id = 0;
    std::uint32_t offset = 0;  // Block offset inside the RU.

    bool operator==(const PhysicalLocation& other) const noexcept {
        return rg_id == other.rg_id && ru_id == other.ru_id &&
               offset == other.offset;
    }
    bool operator!=(const PhysicalLocation& other) const noexcept {
        return !(*this == other);
    }
};

struct WriteResult {
    Status status = Status::Ok;
    BlockCount blocks_written = 0;
    PhysicalLocation first_location{};
    bool gc_performed = false;  // The write path triggered at least one GC cycle.
    std::string message;
};

struct GcResult {
    Status status = Status::Ok;
    RgId rg_id = 0;
    RuId victim_ru = kInvalidId;
    BlockCount relocated_blocks = 0;
    std::uint64_t erase_count = 0;
    std::string message;
};

struct RuSnapshot {
    RuId ru_id = 0;
    RgId rg_id = 0;
    RuState state = RuState::Free;
    RuhId owner_ruh = kInvalidId;  // kSharedGcOwner for the II shared target.
    std::uint32_t capacity_blocks = 0;
    std::uint32_t used_blocks = 0;
    std::uint32_t valid_blocks = 0;
    std::uint32_t invalid_blocks = 0;
    std::uint64_t erase_count = 0;
    std::uint64_t relocated_blocks = 0;
};

struct RuhSnapshot {
    RuhId ruh_id = 0;
    PlacementId pid = 0;
    RgId rg_id = 0;
    Isolation isolation = Isolation::PersistentlyIsolated;
    std::string label;
    RuId active_ru = kInvalidId;
    std::uint64_t rotation_count = 0;
    BlockCount host_blocks = 0;   // Host blocks routed through this RUH.
    BlockCount gc_blocks = 0;     // GC blocks written into this RUH target.
    std::vector<RuId> lineage;
};

struct RgSnapshot {
    RgId rg_id = 0;
    std::uint16_t ru_count = 0;
    RuId shared_ii_target = kInvalidId;
    std::uint64_t gc_cycles = 0;
    BlockCount relocated_blocks = 0;
};

// Precise device-level Write Amplification Factor report.
// WAF = device_blocks_written / host_blocks_written, where device writes
// include every host-programmed block plus every GC relocation block.
struct WafReport {
    BlockCount host_blocks = 0;
    BlockCount device_blocks = 0;
    BlockCount gc_relocated_blocks = 0;
    std::uint64_t gc_cycles = 0;
    BlockCount rejected_pid_writes = 0;
    ByteCount host_bytes = 0;
    ByteCount device_bytes = 0;
    double waf = 0.0;              // Exact ratio as double.
    double gc_overhead_ratio = 0.0;  // gc_relocated / host.
    BlockCount waf_numerator = 0;  // Exact rational numerator (device).
    BlockCount waf_denominator = 0;  // Exact rational denominator (host).
};

enum class EventKind : std::uint8_t {
    RuRotated = 0,       // RUH switched to a new active RU.
    GcReclaimed = 1,     // A victim RU was reclaimed.
    RuhRemapped = 2,     // I/O Management Send RUHU explicit remap.
    PlacementRejected = 3  // Write with an unknown/reserved PID.
};

struct EventRecord {
    std::uint64_t seq = 0;
    EventKind kind = EventKind::RuRotated;
    RgId rg_id = 0;
    RuhId ruh_id = kInvalidId;
    RuId ru_id = kInvalidId;
    RuId other_ru = kInvalidId;
    BlockCount blocks = 0;
};

struct IoMgmtHandleResult {
    RuhId ruh_id = 0;
    Status status = Status::Ok;
    RuId old_ru = kInvalidId;
    RuId new_ru = kInvalidId;
    std::string message;
};

struct IoManagementSendResult {
    Status status = Status::Ok;
    IoMgmtAction action = IoMgmtAction::ReclaimUnitHandleUpdate;
    std::vector<IoMgmtHandleResult> handles;
};

struct AuditReport {
    bool ok = true;
    BlockCount mapped_lbas = 0;
    BlockCount valid_slots = 0;
    std::vector<std::string> violations;
};

// The simulation device. Thread-unsafe by design (storage driver model).
class FdpDevice {
public:
    explicit FdpDevice(FdpConfig config);
    ~FdpDevice();

    FdpDevice(const FdpDevice&) = delete;
    FdpDevice& operator=(const FdpDevice&) = delete;
    FdpDevice(FdpDevice&&) noexcept;
    FdpDevice& operator=(FdpDevice&&) noexcept;

    // Validates a configuration without constructing a device.
    static Status validate_config(const FdpConfig& config);

    const FdpConfig& config() const noexcept;

    // Write one logical block at LBA via the PID's bound RUH.
    WriteResult write(Lba lba, PlacementId pid);
    // Write `count` consecutive logical blocks [first_lba, first_lba+count).
    WriteResult write_range(Lba first_lba, PlacementId pid, BlockCount count);

    // NVMe 2.0 I/O Management Send (modeled actions). Empty ruh_ids means
    // every configured RUH.
    IoManagementSendResult io_management_send(IoMgmtAction action,
                                             const std::vector<RuhId>& ruh_ids = {});
    IoManagementSendResult ruh_update(const std::vector<RuhId>& ruh_ids = {});

    // Explicitly run one worst-invalid-victim GC cycle in one RG.
    GcResult gc_once(RgId rg_id);
    // Run GC cycles in every RG until no Closed victim remains (bounded).
    BlockCount gc_all();

    // LBA -> physical location; nullopt when the LBA has never been written
    // (or its mapping was never present in this simulation lifetime).
    std::optional<PhysicalLocation> locate(Lba lba) const;

    RuSnapshot ru_status(RuId ru_id) const;
    std::vector<RuSnapshot> ru_statuses() const;
    RuhSnapshot ruh_status(RuhId ruh_id) const;
    std::vector<RuhSnapshot> ruh_statuses() const;
    RgSnapshot rg_status(RgId rg_id) const;
    std::vector<RgSnapshot> rg_statuses() const;

    WafReport waf_report() const;
    AuditReport audit() const;
    const std::vector<EventRecord>& events() const;

    BlockCount host_blocks_written() const noexcept;
    BlockCount device_blocks_written() const noexcept;
    BlockCount gc_relocated_blocks() const noexcept;
    std::uint64_t gc_cycles() const noexcept;
    BlockCount rejected_writes() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace fdp
