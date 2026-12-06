#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

#include "protvirt/aes_gcm.hpp"
#include "protvirt/result.hpp"
#include "protvirt/sehdr.hpp"

namespace protvirt {

// Physical 4 KiB frame lifecycle states.
enum class FrameState : uint8_t {
    Host = 0,    // 宿主态: host-owned backing frame; host read/write allowed
    Shared = 1,  // 共享态: explicitly shared with the guest; host r/w allowed
    Secure = 2,  // 安全加密态: secure guest page; host plaintext access denied
    Swapped = 3  // 换出密文态: only authenticated ciphertext held in swap store
};

const char* frame_state_name(FrameState state);

enum class PageError {
    Ok = 0,
    UnknownFrame,         // host frame number out of range
    PayloadSize,          // page buffer is not exactly 4 KiB
    FrameAlreadyBound,    // import into a frame that already has a binding
    GuestAddressAlias,    // same (guest, GPA) already backed by another HPFN
    GuestMismatch,        // request guest id differs from the SEHDR guest
    UnknownKeySlot,       // slot id absent from the validated key-slot array
    Alignment,            // guest physical address not 4 KiB aligned
    AddressBounds,        // GPA outside the SEHDR address window
    GenerationZero,       // import generation must be positive
    TagMismatch,          // page GCM tag/AAD verification failed
    InvalidTransition,    // requested state transition is not in the table
    HostAccessDenied,     // host read/write against a Secure page
    FrameNotResident,     // plaintext unavailable (Swapped) for the access
    SwapRecordMismatch,   // swap record binding does not match the frame
    StaleGeneration,      // swap-in generation older than the frame generation
    CorruptRecord         // swap record malformed
};

const char* page_error_message(PageError error);

// Import request for one encrypted guest page landing in host frame `hpfn`.
struct PageImportRequest {
    uint32_t hpfn = 0;
    uint64_t guest_id = 0;
    uint64_t gpa = 0;
    uint64_t generation = 0;
    uint32_t slot_id = 0;
    ByteSpan ciphertext;  // exactly SEHDR_PAGE_SIZE bytes
    const GcmTagBytes* tag = nullptr;
};

// Persistable ciphertext record produced by swap_out and consumed by swap_in.
struct SwapRecord {
    uint32_t hpfn = 0;
    uint64_t guest_id = 0;
    uint64_t gpa = 0;
    uint64_t generation = 0;
    uint32_t slot_id = 0;
    ByteBuffer ciphertext;  // exactly SEHDR_PAGE_SIZE bytes
    GcmTagBytes tag{};
};

// Sealed page material produced by the (simulated) guest/UV sealing side.
struct SealedPage {
    ByteBuffer ciphertext;
    GcmTagBytes tag{};
};

// Derives the per-page 96-bit GCM nonce from the SEHDR initial IV seed, the
// GPA frame index and the monotonic generation. Combining frame index with
// generation keeps nonces unique across pages and across re-seals.
std::array<uint8_t, GCM_IV_SIZE> derive_page_nonce(
    const std::array<uint8_t, GCM_IV_SIZE>& base_iv, uint64_t gpa_base,
    uint64_t gpa, uint64_t generation);

// Canonical authenticated associated data binding a page to its full
// placement: domain separator + guest id + guest physical address +
// generation + host frame number.
ByteBuffer encode_page_aad(uint64_t guest_id, uint64_t gpa,
                            uint64_t generation, uint32_t hpfn);

// Seals one 4 KiB guest page for import using the slot key and the canonical
// nonce/AAD derivation shared with PageArbiter.
SealedPage seal_guest_page(const SehdrHeader& header, const KeySlot& slot,
                           uint32_t hpfn, uint64_t gpa,
                           uint64_t generation, ByteSpan plaintext);

// Per-frame arbitration record. `plain` is the secure-world plaintext copy
// and is only valid while the frame is Secure or Shared.
struct Frame {
    FrameState state = FrameState::Host;
    uint64_t guest_id = 0;
    uint64_t gpa = 0;
    uint64_t generation = 0;
    uint32_t slot_id = 0;
    std::array<uint8_t, SEHDR_PAGE_SIZE> plain{};
    ByteBuffer ciphertext;
    GcmTagBytes tag{};
};

// Maintains the frame state machine and all binding/rollback checks for one
// validated SEHDR guest over a simulated host physical memory of
// `host_frame_count` 4 KiB frames.
class PageArbiter {
public:
    PageArbiter(const SehdrHeader& header, std::size_t host_frame_count);

    std::size_t frame_count() const { return frames_.size(); }
    FrameState state_of(uint32_t hpfn) const;
    const Frame& frame(uint32_t hpfn) const;
    const SehdrHeader& header() const { return header_; }
    const std::vector<SwapRecord>& swap_journal() const { return journal_; }

    // Host/guest page lifecycle transitions.
    Status<PageError> import_page(const PageImportRequest& request);
    Status<PageError> share_page(uint32_t hpfn);    // Secure -> Shared
    Status<PageError> unshare_page(uint32_t hpfn);   // Shared -> Secure
    Result<SwapRecord, PageError> swap_out(uint32_t hpfn);  // Secure -> Swapped
    Status<PageError> swap_in(const SwapRecord& record);   // Swapped -> Secure
    Status<PageError> release_frame(uint32_t hpfn);         // any -> Host

    // Data-plane access gates.
    Status<PageError> host_read(uint32_t hpfn, MutableByteSpan out) const;
    Status<PageError> host_write(uint32_t hpfn, ByteSpan input);
    Status<PageError> guest_read(uint32_t hpfn, MutableByteSpan out) const;
    Status<PageError> guest_write(uint32_t hpfn, ByteSpan input);

private:
    Status<PageError> verify_page_record(
        uint32_t hpfn, uint64_t guest_id, uint64_t gpa, uint64_t generation,
        uint32_t slot_id, ByteSpan ciphertext, const GcmTagBytes& tag,
        ByteBuffer& plaintext_out) const;

    SehdrHeader header_;
    std::unordered_map<uint32_t, Aes256KeyBytes> slot_keys_;
    std::vector<Frame> frames_;
    std::unordered_map<uint64_t, uint32_t> gpa_to_hpfn_;
    std::vector<SwapRecord> journal_;
};

}  // namespace protvirt
