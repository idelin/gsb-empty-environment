#pragma once

#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace cell::isolation {

inline constexpr std::uint32_t kDefaultLocalStoreBytes = 256u * 1024u;
inline constexpr std::uint32_t kMaximumDmaBytes = 16u * 1024u;
inline constexpr std::size_t kSpuQueueCapacity = 16;
inline constexpr std::size_t kProxyQueueCapacity = 8;
inline constexpr std::size_t kSlbCapacity = 16;
inline constexpr std::uint64_t kSegmentBytes = 1ull << 28;

// The exact architectural bit number is platform/MMIO revision dependent.
// The arbitrator treats this configurable bit as the trusted MFC_SR1
// privilege latch consumed by the DMA and bus decoders.
inline constexpr std::uint32_t kDefaultSr1PrivilegeBit = 1u << 0;
inline constexpr std::uint32_t kDefaultSr1IsolationBit = 1u << 1;

enum class IsolationState : std::uint8_t {
    Normal = 0,
    Isolation_Load = 1,
    Isolated = 2,
    Exit_Scrub = 3,
};

enum class BusMaster : std::uint8_t {
    SpeCore = 0,
    MfcEngine = 1,
    Ppe = 2,
    Mmio = 3,
    ProxyDma = 4,
    ExternalDevice = 5,
};

enum class BusAccessKind : std::uint8_t {
    Read = 0,
    Write = 1,
    InstructionFetch = 2,
};

enum class DmaQueueKind : std::uint8_t {
    Spu = 0,
    Proxy = 1,
};

enum class DmaDirection : std::uint8_t {
    LoadToLocalStore = 0,  // MFC GET: external effective address -> LS
    StoreFromLocalStore = 1, // MFC PUT: LS -> external effective address
};

enum class FaultCode : std::uint32_t {
    None = 0,
    InvalidConfiguration,
    InvalidStateTransition,
    IsolationEntryRequiresPrivilege,
    ForgedMfcSr1Privilege,
    Sr1PrivilegeMismatch,
    ExternalLocalStoreProbe,
    DirectLocalStoreAccessDenied,
    ScrubNotComplete,
    ScrubSkipped,
    LocalStoreBounds,
    DmaAlignment,
    DmaSize,
    DmaOpcode,
    DmaTag,
    DmaQueueFull,
    DmaQueueEmpty,
    SlbInvalid,
    SlbMiss,
    SlbMultiHit,
    SlbPermissionDenied,
    SlbClassMismatch,
    ContextMismatch,
    CrossContextDma,
    QueuePrivilegeViolation,
    FaultLatchClearDenied,
};

struct FaultRecord {
    FaultCode code = FaultCode::None;
    std::uint64_t sequence = 0;
    std::string detail;
};

struct TransactionResult {
    bool accepted = false;
    FaultCode fault = FaultCode::None;
    std::uint64_t sequence = 0;
    std::string detail;

    explicit operator bool() const noexcept { return accepted; }
};

struct ArbitratorConfig {
    std::uint32_t spe_id = 0;
    std::uint32_t local_store_bytes = kDefaultLocalStoreBytes;
    std::size_t spu_queue_capacity = kSpuQueueCapacity;
    std::size_t proxy_queue_capacity = kProxyQueueCapacity;
    std::size_t slb_capacity = kSlbCapacity;
    std::uint32_t sr1_privilege_bit = kDefaultSr1PrivilegeBit;
    std::uint32_t sr1_isolation_bit = kDefaultSr1IsolationBit;
    bool enforce_dma_alignment = true;
    bool enforce_slb = true;
    bool block_external_direct_ls_in_isolation = true;
    bool require_matching_context_for_dma = true;
};

struct BusAccessRequest {
    BusMaster master = BusMaster::SpeCore;
    BusAccessKind access = BusAccessKind::Read;
    std::uint32_t local_store_address = 0;
    std::uint32_t size = 1;
    std::uint32_t context_id = 0;
    std::uint8_t class_id = 0;
    // True only when the caller presents a register snapshot authenticated by
    // the trusted MFC/MMIO write path. Ordinary transaction fields are never
    // allowed to raise privilege by themselves.
    bool authenticated_sr1_privileged = false;
};

struct MfcSr1Write {
    std::uint32_t value = 0;
    BusMaster writer = BusMaster::MfcEngine;
    std::uint32_t context_id = 0;
    bool trusted_privileged_write_path = false;
};

struct SlbEntry {
    bool valid = false;
    std::uint64_t effective_segment_id = 0;
    std::uint64_t translated_base = 0;
    std::uint32_t context_id = 0;
    std::uint8_t class_id = 0;
    bool readable = true;
    bool writable = true;
    bool executable = false;
};

struct SlbTranslation {
    bool hit = false;
    std::size_t entry_index = static_cast<std::size_t>(-1);
    std::uint64_t effective_segment_id = 0;
    std::uint64_t translated_address = 0;
    std::size_t matching_entries = 0;
};

struct DmaCommand {
    std::uint64_t effective_address = 0;
    std::uint32_t local_store_address = 0;
    std::uint32_t size = 0;
    std::uint16_t tag = 0;
    std::uint8_t opcode = 0x40; // MFC_GET_CMD
    DmaDirection direction = DmaDirection::LoadToLocalStore;
    DmaQueueKind queue = DmaQueueKind::Spu;
    BusMaster source = BusMaster::SpeCore;
    std::uint32_t context_id = 0;
    std::uint8_t class_id = 0;
    bool claims_privileged = false;
    // Set by the MFC/MMIO decode path only when this command arrived through
    // an authenticated privileged proxy/channel path. It is never derived
    // from an untrusted command payload.
    bool authenticated_privileged_channel = false;
};

struct AcceptedDmaCommand : DmaCommand {
    std::uint64_t ticket = 0;
    std::uint64_t submitted_sequence = 0;
    SlbTranslation translation{};
};

struct ArbitratorSnapshot {
    IsolationState state = IsolationState::Normal;
    std::uint32_t current_context_id = 0;
    std::uint8_t current_class_id = 0;
    bool sr1_privileged = false;
    bool sr1_isolation = false;
    std::uint32_t sr1_raw = 0;
    bool fault_latched = false;
    FaultRecord first_fault{};
    std::uint64_t rejection_count = 0;
    std::uint64_t accepted_dma_count = 0;
    std::size_t spu_queue_depth = 0;
    std::size_t proxy_queue_depth = 0;
    bool scrub_started = false;
    bool scrub_completed = false;
    std::uint32_t scrubbed_bytes = 0;
    std::uint32_t scrub_generation = 0;
    std::uint32_t isolation_generation = 0;
};

// Thread-safe facade used by the MFC DMA scheduler and SPE bus decoder.
// Every public commit validates the complete request before mutating queue,
// state, SLB, LS image, or fault-visible transaction counters.
class IsolationArbitrator {
public:
    explicit IsolationArbitrator(ArbitratorConfig config = {});
    ~IsolationArbitrator();

    IsolationArbitrator(const IsolationArbitrator&) = delete;
    IsolationArbitrator& operator=(const IsolationArbitrator&) = delete;

    const ArbitratorConfig& config() const noexcept;
    ArbitratorSnapshot snapshot() const;

    // Trusted MFC_SR1 MMIO/channel update. An untrusted writer attempting to
    // set the privilege or isolation bit is rejected and latched.
    TransactionResult write_mfc_sr1(const MfcSr1Write& write);
    std::uint32_t mfc_sr1() const;
    bool sr1_privileged() const;

    // Explicit SLB maintenance. Table writes are also atomic: a duplicate
    // valid segment is rejected rather than silently creating a multi-hit.
    TransactionResult install_slb_entry(const SlbEntry& entry, std::size_t* index = nullptr);
    TransactionResult invalidate_slb_entry(std::size_t index);
    TransactionResult clear_slb();
    SlbTranslation translate_address(std::uint64_t effective_address,
                                     BusAccessKind access,
                                     std::uint32_t context_id,
                                     std::uint8_t class_id) const;
    std::vector<SlbEntry> slb_entries() const;

    // Four-state lifecycle.
    TransactionResult begin_isolation(std::uint32_t context_id, std::uint8_t class_id,
                                     bool authenticated_privileged);
    TransactionResult complete_isolation_load();
    TransactionResult request_exit_isolation();
    TransactionResult begin_exit_scrub(); // Alias for request_exit_isolation.
    TransactionResult scrub_local_store(std::uint32_t offset, std::uint32_t bytes);
    TransactionResult perform_full_scrub();
    TransactionResult complete_exit_isolation();

    // SPE bus decoder path.
    TransactionResult arbitrate_bus_access(const BusAccessRequest& request);

    // MFC DMA scheduler path. The returned command is enqueued only after all
    // checks pass. Pop/complete calls are scheduler bookkeeping and do not
    // weaken arbitration.
    TransactionResult submit_dma_command(const DmaCommand& command,
                                         AcceptedDmaCommand* accepted = nullptr);
    TransactionResult pop_dma_command(DmaQueueKind queue, AcceptedDmaCommand* command = nullptr);
    std::size_t queue_depth(DmaQueueKind queue) const;
    void clear_dma_queues();

    // Local store image is owned only to make forced scrub and direct-bus
    // bounds/observability testable. A real emulator may provide its own LS
    // storage and drive scrub_local_store()/perform_full_scrub() against it.
    std::vector<std::uint8_t> local_store_image() const;
    TransactionResult write_local_store_bytes(std::uint32_t offset, const std::uint8_t* data,
                                              std::uint32_t bytes, BusMaster master);
    TransactionResult read_local_store_bytes(std::uint32_t offset, std::uint8_t* output,
                                             std::uint32_t bytes, BusMaster master) const;
    bool local_store_is_all_zero() const;

    // Sticky fault latch. clear_fault_latch is an explicit emulator/reset or
    // trusted fault-handler action; it never clears a rejected transaction.
    FaultRecord first_fault() const;
    bool fault_latched() const;
    std::uint64_t rejection_count() const;
    TransactionResult clear_fault_latch();

    // Diagnostic counters for integration tests and scheduler telemetry.
    std::uint64_t total_transactions() const;
    std::uint64_t accepted_transactions() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Pure validation helpers are exposed for unit tests and alternative scheduler
// integrations that want to validate a command before constructing a request.
bool dma_alignment_valid(std::uint32_t size, std::uint64_t effective_address,
                         std::uint32_t local_store_address);
bool dma_size_valid(std::uint32_t size);
bool is_known_dma_opcode(std::uint8_t opcode, DmaDirection direction);
const char* state_name(IsolationState state) noexcept;
const char* fault_name(FaultCode fault) noexcept;

} // namespace cell::isolation
