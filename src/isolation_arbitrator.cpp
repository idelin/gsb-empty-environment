#include "cell/isolation/isolation_arbitrator.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <utility>

namespace cell::isolation {
namespace {

bool isPowerOfTwo(std::uint64_t value) noexcept {
    return value != 0 && (value & (value - 1)) == 0;
}

std::uint64_t segmentIdOf(std::uint64_t effectiveAddress) noexcept {
    return effectiveAddress >> 28; // 256 MiB PowerPC-style segment.
}

bool rangeWithin(std::uint32_t offset, std::uint32_t bytes,
                 std::uint32_t capacity) noexcept {
    if (bytes == 0) {
        return false;
    }
    const std::uint64_t end = static_cast<std::uint64_t>(offset) + bytes;
    return end <= static_cast<std::uint64_t>(capacity);
}

bool isExternalDirectMaster(BusMaster master) noexcept {
    return master == BusMaster::Ppe ||
           master == BusMaster::Mmio ||
           master == BusMaster::ProxyDma ||
           master == BusMaster::ExternalDevice;
}

bool isTrustedSr1Writer(const MfcSr1Write& write) noexcept {
    return write.trusted_privileged_write_path &&
           (write.writer == BusMaster::MfcEngine ||
            write.writer == BusMaster::Ppe);
}

} // namespace

bool dma_size_valid(std::uint32_t size) {
    return size > 0 && size <= kMaximumDmaBytes;
}

bool dma_alignment_valid(std::uint32_t size, std::uint64_t effective_address,
                         std::uint32_t local_store_address) {
    if (!dma_size_valid(size)) {
        return false;
    }

    std::uint32_t required_alignment = 0;
    if (size == 1) {
        required_alignment = 1;
    } else if (size == 2) {
        required_alignment = 2;
    } else if (size == 4) {
        required_alignment = 4;
    } else if (size == 8) {
        required_alignment = 8;
    } else if ((size & 0x0Fu) == 0) {
        required_alignment = 16;
    } else {
        return false;
    }

    const std::uint64_t address_mask = static_cast<std::uint64_t>(required_alignment - 1);
    const std::uint64_t ls_mask = static_cast<std::uint64_t>(required_alignment - 1);
    return (effective_address & address_mask) == 0 &&
           (static_cast<std::uint64_t>(local_store_address) & ls_mask) == 0;
}

bool is_known_dma_opcode(std::uint8_t opcode, DmaDirection direction) {
    switch (direction) {
    case DmaDirection::LoadToLocalStore:
        // MFC_GET, GET_BARRIER, GET_FENCE and GET_LIST family.
        return opcode == 0x40u || opcode == 0x41u ||
               opcode == 0x42u || opcode == 0x44u;
    case DmaDirection::StoreFromLocalStore:
        // MFC_PUT, PUT_BARRIER, PUT_FENCE and PUT_LIST family.
        return opcode == 0x20u || opcode == 0x21u ||
               opcode == 0x22u || opcode == 0x24u;
    }
    return false;
}

const char* state_name(IsolationState state) noexcept {
    switch (state) {
    case IsolationState::Normal: return "Normal";
    case IsolationState::Isolation_Load: return "Isolation_Load";
    case IsolationState::Isolated: return "Isolated";
    case IsolationState::Exit_Scrub: return "Exit_Scrub";
    }
    return "Unknown";
}

const char* fault_name(FaultCode fault) noexcept {
    switch (fault) {
    case FaultCode::None: return "None";
    case FaultCode::InvalidConfiguration: return "InvalidConfiguration";
    case FaultCode::InvalidStateTransition: return "InvalidStateTransition";
    case FaultCode::IsolationEntryRequiresPrivilege: return "IsolationEntryRequiresPrivilege";
    case FaultCode::ForgedMfcSr1Privilege: return "ForgedMfcSr1Privilege";
    case FaultCode::Sr1PrivilegeMismatch: return "Sr1PrivilegeMismatch";
    case FaultCode::ExternalLocalStoreProbe: return "ExternalLocalStoreProbe";
    case FaultCode::DirectLocalStoreAccessDenied: return "DirectLocalStoreAccessDenied";
    case FaultCode::ScrubNotComplete: return "ScrubNotComplete";
    case FaultCode::ScrubSkipped: return "ScrubSkipped";
    case FaultCode::LocalStoreBounds: return "LocalStoreBounds";
    case FaultCode::DmaAlignment: return "DmaAlignment";
    case FaultCode::DmaSize: return "DmaSize";
    case FaultCode::DmaOpcode: return "DmaOpcode";
    case FaultCode::DmaTag: return "DmaTag";
    case FaultCode::DmaQueueFull: return "DmaQueueFull";
    case FaultCode::DmaQueueEmpty: return "DmaQueueEmpty";
    case FaultCode::SlbInvalid: return "SlbInvalid";
    case FaultCode::SlbMiss: return "SlbMiss";
    case FaultCode::SlbMultiHit: return "SlbMultiHit";
    case FaultCode::SlbPermissionDenied: return "SlbPermissionDenied";
    case FaultCode::SlbClassMismatch: return "SlbClassMismatch";
    case FaultCode::ContextMismatch: return "ContextMismatch";
    case FaultCode::CrossContextDma: return "CrossContextDma";
    case FaultCode::QueuePrivilegeViolation: return "QueuePrivilegeViolation";
    case FaultCode::FaultLatchClearDenied: return "FaultLatchClearDenied";
    }
    return "UnknownFault";
}

struct IsolationArbitrator::Impl {
    explicit Impl(ArbitratorConfig configuration) : config(std::move(configuration)) {
        if (config.local_store_bytes == 0 ||
            !isPowerOfTwo(config.local_store_bytes) ||
            config.local_store_bytes < 16u) {
            throw std::invalid_argument("local_store_bytes must be a power-of-two >= 16");
        }
        if (config.spu_queue_capacity == 0 || config.proxy_queue_capacity == 0 ||
            config.slb_capacity == 0) {
            throw std::invalid_argument("queue and SLB capacities must be non-zero");
        }
        if (config.sr1_privilege_bit == 0 ||
            config.sr1_isolation_bit == 0 ||
            !isPowerOfTwo(config.sr1_privilege_bit) ||
            !isPowerOfTwo(config.sr1_isolation_bit) ||
            (config.sr1_privilege_bit & config.sr1_isolation_bit) != 0) {
            throw std::invalid_argument("MFC_SR1 privilege/isolation bits must be distinct powers of two");
        }

        local_store.assign(config.local_store_bytes, std::uint8_t{0});
        scrub_coverage.assign(config.local_store_bytes, std::uint8_t{0});
        slb_table.resize(config.slb_capacity);
    }

    TransactionResult accepted(std::uint64_t sequence, std::string detail) const {
        return TransactionResult{true, FaultCode::None, sequence, std::move(detail)};
    }

    TransactionResult rejected(std::uint64_t sequence, FaultCode code,
                               std::string detail) {
        ++rejection_count_value;
        if (!fault_latched) {
            fault_latched = true;
            first_fault_record = FaultRecord{code, sequence, detail};
        }
        return TransactionResult{false, code, sequence, std::move(detail)};
    }

    bool sr1Bit(std::uint32_t bit) const noexcept {
        return (sr1_raw & bit) != 0;
    }

    bool localStoreAllZeroLocked() const {
        return std::all_of(local_store.begin(), local_store.end(),
                           [](std::uint8_t value) { return value == 0; });
    }

    SlbTranslation translateLocked(std::uint64_t effective_address,
                                   std::uint32_t context_id,
                                   std::uint8_t class_id) const {
        SlbTranslation translation;
        translation.effective_segment_id = segmentIdOf(effective_address);
        (void)context_id;
        (void)class_id;

        for (std::size_t index = 0; index < slb_table.size(); ++index) {
            const SlbEntry& entry = slb_table[index];
            if (!entry.valid || entry.effective_segment_id != translation.effective_segment_id) {
                continue;
            }
            ++translation.matching_entries;
            if (translation.entry_index == static_cast<std::size_t>(-1)) {
                translation.entry_index = index;
            }
        }

        if (translation.matching_entries != 1) {
            return translation;
        }

        const SlbEntry& entry = slb_table[translation.entry_index];
        const std::uint64_t offset = effective_address & (kSegmentBytes - 1);
        if (entry.translated_base > std::numeric_limits<std::uint64_t>::max() - offset) {
            translation.entry_index = static_cast<std::size_t>(-1);
            return translation;
        }

        translation.hit = true;
        translation.translated_address = entry.translated_base + offset;
        return translation;
    }

    TransactionResult checkTranslationLocked(std::uint64_t effective_address,
                                              BusAccessKind access,
                                              std::uint32_t context_id,
                                              std::uint8_t class_id,
                                              std::uint64_t sequence,
                                              SlbTranslation& translation) {
        translation = translateLocked(effective_address, context_id, class_id);

        if (translation.matching_entries == 0) {
            return rejected(sequence, FaultCode::SlbMiss,
                            "no valid SLB entry for effective segment 0x" +
                            std::to_string(translation.effective_segment_id));
        }
        if (translation.matching_entries > 1) {
            return rejected(sequence, FaultCode::SlbMultiHit,
                            std::to_string(translation.matching_entries) +
                            " valid SLB entries match effective segment 0x" +
                            std::to_string(translation.effective_segment_id));
        }
        if (!translation.hit || translation.entry_index >= slb_table.size()) {
            return rejected(sequence, FaultCode::SlbInvalid,
                            "SLB translation overflow or invalid entry");
        }

        const SlbEntry& entry = slb_table[translation.entry_index];
        if (config.require_matching_context_for_dma && entry.context_id != context_id) {
            return rejected(sequence, FaultCode::ContextMismatch,
                            "SLB context 0x" + std::to_string(entry.context_id) +
                            " does not match transaction context 0x" +
                            std::to_string(context_id));
        }
        if (entry.class_id != class_id) {
            return rejected(sequence, FaultCode::SlbClassMismatch,
                            "SLB Class ID " + std::to_string(entry.class_id) +
                            " does not match channel Class ID " + std::to_string(class_id));
        }
        if (access == BusAccessKind::Read && !entry.readable) {
            return rejected(sequence, FaultCode::SlbPermissionDenied,
                            "SLB entry denies read access");
        }
        if (access == BusAccessKind::Write && !entry.writable) {
            return rejected(sequence, FaultCode::SlbPermissionDenied,
                            "SLB entry denies write access");
        }
        if (access == BusAccessKind::InstructionFetch && !entry.executable) {
            return rejected(sequence, FaultCode::SlbPermissionDenied,
                            "SLB entry denies instruction fetch");
        }
        return accepted(sequence, "SLB translation and protection checks passed");
    }

    TransactionResult writeSr1Locked(const MfcSr1Write& write, std::uint64_t sequence) {
        if (!isTrustedSr1Writer(write)) {
            return rejected(sequence, FaultCode::ForgedMfcSr1Privilege,
                            "MFC_SR1 is a privileged register; an unauthenticated writer cannot modify it");
        }

        const bool wants_isolation = (write.value & config.sr1_isolation_bit) != 0;
        const bool current_isolation = sr1Bit(config.sr1_isolation_bit);
        if (state != IsolationState::Normal && write.context_id != 0 &&
            write.context_id != current_context_id &&
            write.writer != BusMaster::MfcEngine) {
            return rejected(sequence, FaultCode::ContextMismatch,
                            "MFC_SR1 write belongs to a different isolation context");
        }
        if (state != IsolationState::Normal && current_isolation && !wants_isolation) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "MFC_SR1 isolation bit cannot be cleared before Exit_Scrub completion");
        }

        sr1_raw = write.value;
        return accepted(sequence, "MFC_SR1 accepted");
    }

    TransactionResult installSlbLocked(const SlbEntry& entry, std::size_t* output_index,
                                       std::uint64_t sequence) {
        if (!entry.valid) {
            return rejected(sequence, FaultCode::SlbInvalid,
                            "SLB install requires a valid entry");
        }
        if (entry.effective_segment_id > (1ull << 36) - 1ull) {
            return rejected(sequence, FaultCode::SlbInvalid,
                            "effective segment ID exceeds the 36-bit PowerPC ESID field");
        }
        if ((entry.translated_base & (kSegmentBytes - 1)) != 0) {
            return rejected(sequence, FaultCode::SlbInvalid,
                            "translated SLB base must be 256 MiB aligned");
        }

        for (std::size_t index = 0; index < slb_table.size(); ++index) {
            if (slb_table[index].valid &&
                slb_table[index].effective_segment_id == entry.effective_segment_id) {
                return rejected(sequence, FaultCode::SlbMultiHit,
                                "refusing duplicate valid SLB segment at index " +
                                std::to_string(index));
            }
        }

        std::size_t slot = slb_table.size();
        for (std::size_t index = 0; index < slb_table.size(); ++index) {
            if (!slb_table[index].valid) {
                slot = index;
                break;
            }
        }
        if (slot == slb_table.size()) {
            return rejected(sequence, FaultCode::SlbInvalid, "SLB table is full");
        }

        slb_table[slot] = entry;
        if (output_index != nullptr) {
            *output_index = slot;
        }
        return accepted(sequence, "SLB entry installed at index " + std::to_string(slot));
    }

    TransactionResult beginIsolationLocked(std::uint32_t context_id, std::uint8_t class_id,
                                           bool authenticated_privileged,
                                           std::uint64_t sequence) {
        if (state != IsolationState::Normal) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            std::string{"isolation entry requires Normal state, current="} +
                            state_name(state));
        }
        if (context_id == 0) {
            return rejected(sequence, FaultCode::ContextMismatch,
                            "isolation context ID 0 is reserved for Normal operation");
        }
        if (!authenticated_privileged) {
            return rejected(sequence, FaultCode::IsolationEntryRequiresPrivilege,
                            "isolation entry requires an authenticated privileged request");
        }
        if (!sr1Bit(config.sr1_privilege_bit)) {
            return rejected(sequence, FaultCode::Sr1PrivilegeMismatch,
                            "authenticated privilege is not latched in MFC_SR1");
        }

        state = IsolationState::Isolation_Load;
        current_context_id = context_id;
        current_class_id = class_id;
        ++isolation_generation;
        scrub_started = false;
        scrub_completed = false;
        scrubbed_bytes = 0;
        scrub_coverage.assign(config.local_store_bytes, std::uint8_t{0});
        sr1_raw |= config.sr1_isolation_bit;
        return accepted(sequence, "entered Isolation_Load for context 0x" +
                                  std::to_string(context_id));
    }

    TransactionResult completeIsolationLoadLocked(std::uint64_t sequence) {
        if (state != IsolationState::Isolation_Load) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "Isolation_Load can only complete from Isolation_Load");
        }
        if (!sr1Bit(config.sr1_privilege_bit)) {
            return rejected(sequence, FaultCode::IsolationEntryRequiresPrivilege,
                            "MFC_SR1 privilege was lost during Isolation_Load");
        }
        state = IsolationState::Isolated;
        sr1_raw |= config.sr1_isolation_bit;
        return accepted(sequence, "isolation load complete; SPE is Isolated");
    }

    TransactionResult requestExitLocked(std::uint64_t sequence) {
        if (state == IsolationState::Exit_Scrub) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "Exit_Scrub is already in progress");
        }
        if (state != IsolationState::Isolated) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "exit isolation requires Isolated state");
        }

        state = IsolationState::Exit_Scrub;
        scrub_started = true;
        scrub_completed = false;
        scrubbed_bytes = 0;
        scrub_coverage.assign(config.local_store_bytes, std::uint8_t{0});
        ++scrub_generation;
        return accepted(sequence, "entered Exit_Scrub; full LS erasure is mandatory");
    }

    TransactionResult scrubRangeLocked(std::uint32_t offset, std::uint32_t bytes,
                                       std::uint64_t sequence) {
        if (state != IsolationState::Exit_Scrub) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "LS scrub is only permitted in Exit_Scrub");
        }
        if (!rangeWithin(offset, bytes, config.local_store_bytes)) {
            return rejected(sequence, FaultCode::LocalStoreBounds,
                            "scrub range exceeds local store");
        }

        std::fill(local_store.begin() + offset,
                  local_store.begin() + static_cast<std::ptrdiff_t>(offset + bytes),
                  std::uint8_t{0});
        std::uint32_t newly_covered = 0;
        for (std::uint32_t index = offset; index < offset + bytes; ++index) {
            if (scrub_coverage[index] == 0) {
                scrub_coverage[index] = 1;
                ++newly_covered;
            }
        }
        scrubbed_bytes += newly_covered;
        if (scrubbed_bytes == config.local_store_bytes) {
            scrub_completed = true;
        }
        return accepted(sequence, "scrubbed " + std::to_string(bytes) +
                                  " LS bytes; coverage=" + std::to_string(scrubbed_bytes));
    }

    TransactionResult performFullScrubLocked(std::uint64_t sequence) {
        if (state != IsolationState::Exit_Scrub) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "full LS scrub is only permitted in Exit_Scrub");
        }
        std::fill(local_store.begin(), local_store.end(), std::uint8_t{0});
        std::fill(scrub_coverage.begin(), scrub_coverage.end(), std::uint8_t{1});
        scrubbed_bytes = config.local_store_bytes;
        scrub_completed = true;
        return accepted(sequence, "forced full LS zero scrub completed");
    }

    TransactionResult completeExitLocked(std::uint64_t sequence) {
        if (state == IsolationState::Isolated) {
            return rejected(sequence, FaultCode::ScrubSkipped,
                            "exit requested directly from Isolated without Exit_Scrub");
        }
        if (state != IsolationState::Exit_Scrub) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "complete exit requires Exit_Scrub");
        }
        if (!scrub_completed || scrubbed_bytes != config.local_store_bytes ||
            !localStoreAllZeroLocked()) {
            return rejected(sequence, FaultCode::ScrubNotComplete,
                            "LS has not been fully covered by a verified zero scrub");
        }

        const std::uint32_t exiting_context = current_context_id;
        state = IsolationState::Normal;
        current_context_id = 0;
        current_class_id = 0;
        scrub_started = false;
        scrub_completed = false;
        scrubbed_bytes = 0;
        scrub_coverage.clear();
        sr1_raw &= ~config.sr1_isolation_bit;

        for (SlbEntry& entry : slb_table) {
            if (entry.valid && entry.context_id == exiting_context) {
                entry = SlbEntry{};
            }
        }
        spu_queue.clear();
        proxy_queue.clear();
        return accepted(sequence, "isolation exited after verified full LS scrub");
    }

    TransactionResult arbitrateBusLocked(const BusAccessRequest& request,
                                         std::uint64_t sequence) {
        if (request.size == 0) {
            return rejected(sequence, FaultCode::InvalidConfiguration,
                            "bus access size must be non-zero");
        }
        if (!rangeWithin(request.local_store_address, request.size,
                         config.local_store_bytes)) {
            return rejected(sequence, FaultCode::LocalStoreBounds,
                            "bus access exceeds 256 KiB local store");
        }

        const bool sr1_privileged = sr1Bit(config.sr1_privilege_bit);
        if (request.authenticated_sr1_privileged && !sr1_privileged) {
            return rejected(sequence, FaultCode::ForgedMfcSr1Privilege,
                            "bus transaction asserts authenticated SR1 privilege while latch is clear");
        }

        const bool protected_state = state != IsolationState::Normal;
        if (config.block_external_direct_ls_in_isolation &&
            protected_state && isExternalDirectMaster(request.master)) {
            return rejected(sequence, FaultCode::ExternalLocalStoreProbe,
                            std::string{"external "} +
                            (request.master == BusMaster::Ppe ? "PPE" :
                             request.master == BusMaster::Mmio ? "MMIO" :
                             request.master == BusMaster::ProxyDma ? "proxy DMA" : "device") +
                            " attempted direct LS access in " + state_name(state));
        }
        if (request.master == BusMaster::SpeCore && protected_state &&
            request.context_id != current_context_id) {
            return rejected(sequence, FaultCode::ContextMismatch,
                            "SPE core bus transaction uses a different isolation context");
        }
        return accepted(sequence, "bus access decoded and permitted");
    }

    TransactionResult submitDmaLocked(const DmaCommand& command,
                                      AcceptedDmaCommand* accepted_output,
                                      std::uint64_t sequence) {
        if (!is_known_dma_opcode(command.opcode, command.direction)) {
            return rejected(sequence, FaultCode::DmaOpcode,
                            "unknown or direction-inconsistent MFC DMA opcode 0x" +
                            [&] { char buffer[4]; std::snprintf(buffer, sizeof(buffer), "%02X", command.opcode); return std::string(buffer); }());
        }
        if (!dma_size_valid(command.size)) {
            return rejected(sequence, FaultCode::DmaSize,
                            "DMA size must be in [1, 16384]");
        }
        if (config.enforce_dma_alignment &&
            !dma_alignment_valid(command.size, command.effective_address,
                                 command.local_store_address)) {
            return rejected(sequence, FaultCode::DmaAlignment,
                            "DMA size/address alignment violates Cell natural-alignment rules");
        }
        if (command.tag > 0x1Fu) {
            return rejected(sequence, FaultCode::DmaTag,
                            "DMA tag group ID must fit in 5 bits (0..31)");
        }
        if (!rangeWithin(command.local_store_address, command.size,
                         config.local_store_bytes)) {
            return rejected(sequence, FaultCode::LocalStoreBounds,
                            "DMA LS range crosses the local store boundary");
        }

        const std::size_t capacity = command.queue == DmaQueueKind::Spu
                                          ? config.spu_queue_capacity
                                          : config.proxy_queue_capacity;
        const std::size_t depth = command.queue == DmaQueueKind::Spu
                                      ? spu_queue.size()
                                      : proxy_queue.size();
        if (depth >= capacity) {
            return rejected(sequence, FaultCode::DmaQueueFull,
                            std::string{command.queue == DmaQueueKind::Spu ? "SPU" : "proxy"} +
                            " DMA command queue is full");
        }

        if (command.queue == DmaQueueKind::Spu &&
            command.source != BusMaster::SpeCore) {
            return rejected(sequence, FaultCode::QueuePrivilegeViolation,
                            "SPU DMA queue accepts only SPE-channel initiated commands");
        }
        if (command.queue == DmaQueueKind::Proxy &&
            command.source == BusMaster::SpeCore) {
            return rejected(sequence, FaultCode::QueuePrivilegeViolation,
                            "SPE core must use the SPU DMA command queue");
        }
        if (state == IsolationState::Isolated &&
            command.queue == DmaQueueKind::Proxy &&
            command.source != BusMaster::MfcEngine &&
            !command.authenticated_privileged_channel) {
            return rejected(sequence, FaultCode::QueuePrivilegeViolation,
                            "external proxy DMA channel is not authenticated for isolated LS");
        }

        if (command.claims_privileged && !sr1Bit(config.sr1_privilege_bit)) {
            return rejected(sequence, FaultCode::ForgedMfcSr1Privilege,
                            "DMA command claims privileged channel without MFC_SR1 privilege latch");
        }

        if (state == IsolationState::Exit_Scrub) {
            return rejected(sequence, FaultCode::InvalidStateTransition,
                            "DMA submission is suspended while Exit_Scrub erases LS");
        }

        if (config.require_matching_context_for_dma &&
            command.context_id != current_context_id) {
            return rejected(sequence, FaultCode::CrossContextDma,
                            "DMA context 0x" + std::to_string(command.context_id) +
                            " is outside active context 0x" +
                            std::to_string(current_context_id));
        }
        if (state != IsolationState::Normal && command.class_id != current_class_id) {
            return rejected(sequence, FaultCode::SlbClassMismatch,
                            "DMA channel Class ID does not match active isolation class");
        }
        if (state == IsolationState::Isolated &&
            !sr1Bit(config.sr1_privilege_bit)) {
            return rejected(sequence, FaultCode::Sr1PrivilegeMismatch,
                            "isolated DMA channel requires latched MFC_SR1 privilege");
        }

        SlbTranslation translation;
        if (config.enforce_slb) {
            const BusAccessKind external_access =
                command.direction == DmaDirection::LoadToLocalStore
                    ? BusAccessKind::Read
                    : BusAccessKind::Write;
            TransactionResult translation_result = checkTranslationLocked(
                command.effective_address, external_access, command.context_id,
                command.class_id, sequence, translation);
            if (!translation_result.accepted) {
                return translation_result;
            }
        } else {
            translation.hit = true;
            translation.effective_segment_id = segmentIdOf(command.effective_address);
            translation.translated_address = command.effective_address;
            translation.matching_entries = 1;
        }

        AcceptedDmaCommand enqueued;
        static_cast<DmaCommand&>(enqueued) = command;
        enqueued.ticket = ++ticket_counter;
        enqueued.submitted_sequence = sequence;
        enqueued.translation = translation;

        if (command.queue == DmaQueueKind::Spu) {
            spu_queue.push_back(enqueued);
        } else {
            proxy_queue.push_back(enqueued);
        }
        ++accepted_dma_count;
        if (accepted_output != nullptr) {
            *accepted_output = enqueued;
        }
        return accepted(sequence, "DMA command atomically validated and enqueued");
    }

    ArbitratorConfig config;
    mutable std::mutex mutex;

    IsolationState state = IsolationState::Normal;
    std::uint32_t current_context_id = 0;
    std::uint8_t current_class_id = 0;
    std::uint32_t sr1_raw = 0;

    std::uint32_t isolation_generation = 0;
    std::uint32_t scrub_generation = 0;
    bool scrub_started = false;
    bool scrub_completed = false;
    std::uint32_t scrubbed_bytes = 0;

    std::vector<std::uint8_t> local_store;
    std::vector<std::uint8_t> scrub_coverage;
    std::vector<SlbEntry> slb_table;
    std::deque<AcceptedDmaCommand> spu_queue;
    std::deque<AcceptedDmaCommand> proxy_queue;

    bool fault_latched = false;
    FaultRecord first_fault_record;
    std::uint64_t rejection_count_value = 0;
    std::uint64_t accepted_dma_count = 0;
    std::uint64_t total_transaction_count = 0;
    std::uint64_t accepted_transaction_count = 0;
    std::uint64_t ticket_counter = 0;
    std::uint64_t sequence_counter = 0;
};

IsolationArbitrator::IsolationArbitrator(ArbitratorConfig config)
    : impl_(std::make_unique<Impl>(std::move(config))) {}

IsolationArbitrator::~IsolationArbitrator() = default;

const ArbitratorConfig& IsolationArbitrator::config() const noexcept {
    return impl_->config;
}

ArbitratorSnapshot IsolationArbitrator::snapshot() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    ArbitratorSnapshot snapshot;
    snapshot.state = impl_->state;
    snapshot.current_context_id = impl_->current_context_id;
    snapshot.current_class_id = impl_->current_class_id;
    snapshot.sr1_privileged = impl_->sr1Bit(impl_->config.sr1_privilege_bit);
    snapshot.sr1_isolation = impl_->sr1Bit(impl_->config.sr1_isolation_bit);
    snapshot.sr1_raw = impl_->sr1_raw;
    snapshot.fault_latched = impl_->fault_latched;
    snapshot.first_fault = impl_->first_fault_record;
    snapshot.rejection_count = impl_->rejection_count_value;
    snapshot.accepted_dma_count = impl_->accepted_dma_count;
    snapshot.spu_queue_depth = impl_->spu_queue.size();
    snapshot.proxy_queue_depth = impl_->proxy_queue.size();
    snapshot.scrub_started = impl_->scrub_started;
    snapshot.scrub_completed = impl_->scrub_completed;
    snapshot.scrubbed_bytes = impl_->scrubbed_bytes;
    snapshot.scrub_generation = impl_->scrub_generation;
    snapshot.isolation_generation = impl_->isolation_generation;
    return snapshot;
}

TransactionResult IsolationArbitrator::write_mfc_sr1(const MfcSr1Write& write) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.writeSr1Locked(write, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

std::uint32_t IsolationArbitrator::mfc_sr1() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->sr1_raw;
}

bool IsolationArbitrator::sr1_privileged() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->sr1Bit(impl_->config.sr1_privilege_bit);
}

TransactionResult IsolationArbitrator::install_slb_entry(const SlbEntry& entry,
                                                         std::size_t* index) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.installSlbLocked(entry, index, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::invalidate_slb_entry(std::size_t index) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result;
    result.sequence = sequence;
    if (index >= core.slb_table.size()) {
        result = core.rejected(sequence, FaultCode::SlbInvalid, "SLB index out of range");
    } else {
        core.slb_table[index] = SlbEntry{};
        result = core.accepted(sequence, "SLB entry invalidated");
    }
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::clear_slb() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    std::fill(core.slb_table.begin(), core.slb_table.end(), SlbEntry{});
    TransactionResult result = core.accepted(sequence, "SLB cleared");
    result.sequence = sequence;
    ++core.accepted_transaction_count;
    return result;
}

SlbTranslation IsolationArbitrator::translate_address(std::uint64_t effective_address,
                                                     BusAccessKind access,
                                                     std::uint32_t context_id,
                                                     std::uint8_t class_id) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    (void)access;
    (void)context_id;
    (void)class_id;
    return impl_->translateLocked(effective_address, context_id, class_id);
}

std::vector<SlbEntry> IsolationArbitrator::slb_entries() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->slb_table;
}

TransactionResult IsolationArbitrator::begin_isolation(
        std::uint32_t context_id, std::uint8_t class_id,
        bool authenticated_privileged) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.beginIsolationLocked(
        context_id, class_id, authenticated_privileged, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::complete_isolation_load() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.completeIsolationLoadLocked(sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::request_exit_isolation() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.requestExitLocked(sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::begin_exit_scrub() {
    return request_exit_isolation();
}

TransactionResult IsolationArbitrator::scrub_local_store(std::uint32_t offset,
                                                         std::uint32_t bytes) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.scrubRangeLocked(offset, bytes, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::perform_full_scrub() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.performFullScrubLocked(sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::complete_exit_isolation() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.completeExitLocked(sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::arbitrate_bus_access(
        const BusAccessRequest& request) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.arbitrateBusLocked(request, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::submit_dma_command(
        const DmaCommand& command, AcceptedDmaCommand* accepted) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result = core.submitDmaLocked(command, accepted, sequence);
    result.sequence = sequence;
    if (result.accepted) {
        ++core.accepted_transaction_count;
    }
    return result;
}

TransactionResult IsolationArbitrator::pop_dma_command(
        DmaQueueKind queue, AcceptedDmaCommand* command) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    TransactionResult result;
    result.sequence = sequence;
    std::deque<AcceptedDmaCommand>& pending =
        queue == DmaQueueKind::Spu ? core.spu_queue : core.proxy_queue;
    if (pending.empty()) {
        result.fault = FaultCode::DmaQueueEmpty;
        result.detail = "DMA queue is empty";
        return result;
    }
    AcceptedDmaCommand popped = std::move(pending.front());
    pending.pop_front();
    if (command != nullptr) {
        *command = std::move(popped);
    }
    result.accepted = true;
    result.detail = "DMA command popped";
    ++core.accepted_transaction_count;
    return result;
}

std::size_t IsolationArbitrator::queue_depth(DmaQueueKind queue) const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return queue == DmaQueueKind::Spu ? impl_->spu_queue.size()
                                      : impl_->proxy_queue.size();
}

void IsolationArbitrator::clear_dma_queues() {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    impl_->spu_queue.clear();
    impl_->proxy_queue.clear();
}

std::vector<std::uint8_t> IsolationArbitrator::local_store_image() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->local_store;
}

TransactionResult IsolationArbitrator::write_local_store_bytes(
        std::uint32_t offset, const std::uint8_t* data, std::uint32_t bytes,
        BusMaster master) {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    BusAccessRequest request;
    request.master = master;
    request.access = BusAccessKind::Write;
    request.local_store_address = offset;
    request.size = bytes;
    request.context_id = core.current_context_id;
    request.class_id = core.current_class_id;

    TransactionResult verdict = core.arbitrateBusLocked(request, sequence);
    if (!verdict.accepted) {
        verdict.sequence = sequence;
        return verdict;
    }
    if (bytes != 0 && data == nullptr) {
        TransactionResult result = core.rejected(sequence, FaultCode::InvalidConfiguration,
                                                 "LS write data pointer is null");
        result.sequence = sequence;
        return result;
    }
    std::memcpy(core.local_store.data() + offset, data, bytes);
    TransactionResult result = core.accepted(sequence, "LS bytes written");
    result.sequence = sequence;
    ++core.accepted_transaction_count;
    return result;
}

TransactionResult IsolationArbitrator::read_local_store_bytes(
        std::uint32_t offset, std::uint8_t* output, std::uint32_t bytes,
        BusMaster master) const {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    BusAccessRequest request;
    request.master = master;
    request.access = BusAccessKind::Read;
    request.local_store_address = offset;
    request.size = bytes;
    request.context_id = core.current_context_id;
    request.class_id = core.current_class_id;

    TransactionResult verdict = core.arbitrateBusLocked(request, sequence);
    if (!verdict.accepted) {
        verdict.sequence = sequence;
        return verdict;
    }
    if (bytes != 0 && output == nullptr) {
        TransactionResult result = core.rejected(sequence, FaultCode::InvalidConfiguration,
                                                 "LS read output pointer is null");
        result.sequence = sequence;
        return result;
    }
    std::memcpy(output, core.local_store.data() + offset, bytes);
    TransactionResult result = core.accepted(sequence, "LS bytes read");
    result.sequence = sequence;
    ++core.accepted_transaction_count;
    return result;
}

bool IsolationArbitrator::local_store_is_all_zero() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->localStoreAllZeroLocked();
}

FaultRecord IsolationArbitrator::first_fault() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->first_fault_record;
}

bool IsolationArbitrator::fault_latched() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->fault_latched;
}

std::uint64_t IsolationArbitrator::rejection_count() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->rejection_count_value;
}

TransactionResult IsolationArbitrator::clear_fault_latch() {
    Impl& core = *impl_;
    std::lock_guard<std::mutex> lock(core.mutex);
    const std::uint64_t sequence = ++core.sequence_counter;
    ++core.total_transaction_count;
    core.fault_latched = false;
    core.first_fault_record = FaultRecord{};
    TransactionResult result = core.accepted(sequence, "fault latch cleared by trusted reset handler");
    result.sequence = sequence;
    ++core.accepted_transaction_count;
    return result;
}

std::uint64_t IsolationArbitrator::total_transactions() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->total_transaction_count;
}

std::uint64_t IsolationArbitrator::accepted_transactions() const {
    std::lock_guard<std::mutex> lock(impl_->mutex);
    return impl_->accepted_transaction_count;
}

} // namespace cell::isolation
