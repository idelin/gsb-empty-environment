#include "protvirt/page_arbiter.hpp"

#include <cstring>
#include <limits>
#include <utility>

namespace protvirt {

const char* frame_state_name(FrameState state) {
    switch (state) {
        case FrameState::Host: return "host";
        case FrameState::Shared: return "shared";
        case FrameState::Secure: return "secure";
        case FrameState::Swapped: return "swapped";
    }
    return "unknown";
}

const char* page_error_message(PageError error) {
    switch (error) {
        case PageError::Ok: return "ok";
        case PageError::UnknownFrame: return "host frame number out of range";
        case PageError::PayloadSize: return "page payload must be exactly 4096 bytes";
        case PageError::FrameAlreadyBound: return "frame already bound to a guest page (double import)";
        case PageError::GuestAddressAlias: return "guest physical address already aliased to another host frame";
        case PageError::GuestMismatch: return "request guest id does not match SEHDR guest";
        case PageError::UnknownKeySlot: return "key slot id not present in SEHDR key array";
        case PageError::Alignment: return "guest physical address is not 4 KiB aligned";
        case PageError::AddressBounds: return "guest physical address outside SEHDR window";
        case PageError::GenerationZero: return "page generation must be nonzero";
        case PageError::TagMismatch: return "page ciphertext authentication failed (tag/binding mismatch)";
        case PageError::InvalidTransition: return "illegal frame state transition";
        case PageError::HostAccessDenied: return "host access to a non-shared secure page denied";
        case PageError::FrameNotResident: return "page is swapped out; plaintext not resident";
        case PageError::SwapRecordMismatch: return "swap record binding does not match frame";
        case PageError::StaleGeneration: return "stale generation: old swapped page rollback rejected";
        case PageError::CorruptRecord: return "swap record malformed";
    }
    return "unknown page error";
}

std::array<uint8_t, GCM_IV_SIZE> derive_page_nonce(
    const std::array<uint8_t, GCM_IV_SIZE>& base_iv, uint64_t gpa_base,
    uint64_t gpa, uint64_t generation) {
    std::array<uint8_t, GCM_IV_SIZE> nonce = base_iv;
    const uint64_t frame_index = (gpa - gpa_base) / SEHDR_PAGE_SIZE;
    // 32-bit frame index + 32-bit generation in the tail; the leading 4 bytes
    // retain the SEHDR initial-IV domain seed.
    const uint64_t tail =
        ((frame_index & 0xFFFFFFFFULL) << 32) |
        (generation & 0xFFFFFFFFULL);
    be_store64(nonce.data() + 4, tail);
    return nonce;
}

ByteBuffer encode_page_aad(uint64_t guest_id, uint64_t gpa,
                            uint64_t generation, uint32_t hpfn) {
    ByteBuffer aad;
    aad.reserve(32);
    const uint8_t domain[4] = {0x47, 0x53, 0x42, 0x50};  // "GSBP"
    aad.insert(aad.end(), domain, domain + sizeof(domain));
    uint8_t words[8];
    be_store64(words, guest_id);
    aad.insert(aad.end(), words, words + 8);
    be_store64(words, gpa);
    aad.insert(aad.end(), words, words + 8);
    be_store64(words, generation);
    aad.insert(aad.end(), words, words + 8);
    uint8_t hpfn_bytes[4];
    be_store32(hpfn_bytes, hpfn);
    aad.insert(aad.end(), hpfn_bytes, hpfn_bytes + 4);
    return aad;
}

SealedPage seal_guest_page(const SehdrHeader& header, const KeySlot& slot,
                           uint32_t hpfn, uint64_t gpa, uint64_t generation,
                           ByteSpan plaintext) {
    SealedPage sealed_page;
    const std::array<uint8_t, GCM_IV_SIZE> nonce =
        derive_page_nonce(header.iv, header.gpa_base, gpa, generation);
    const ByteBuffer aad =
        encode_page_aad(header.guest_id, gpa, generation, hpfn);
    Aes256Gcm gcm(slot.key);
    GcmSealed sealed;
    bool ok = gcm.seal(ByteSpan(nonce), ByteSpan(aad), plaintext, sealed);
    if (ok) {
        sealed_page.ciphertext = std::move(sealed.ciphertext);
        sealed_page.tag = sealed.tag;
    }
    return sealed_page;
}

PageArbiter::PageArbiter(const SehdrHeader& header,
                         std::size_t host_frame_count)
    : header_(header), frames_(host_frame_count) {
    for (const KeySlot& slot : header_.slots) {
        slot_keys_.emplace(slot.slot_id, slot.key);
    }
}

FrameState PageArbiter::state_of(uint32_t hpfn) const {
    if (hpfn >= frames_.size()) return FrameState::Host;
    return frames_[hpfn].state;
}

const Frame& PageArbiter::frame(uint32_t hpfn) const {
    return frames_[hpfn];
}

Status<PageError> PageArbiter::verify_page_record(
    uint32_t hpfn, uint64_t guest_id, uint64_t gpa, uint64_t generation,
    uint32_t slot_id, ByteSpan ciphertext, const GcmTagBytes& tag,
    ByteBuffer& plaintext_out) const {
    if (ciphertext.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    auto key_it = slot_keys_.find(slot_id);
    if (key_it == slot_keys_.end()) {
        return Status<PageError>(PageError::UnknownKeySlot);
    }
    if (guest_id != header_.guest_id) {
        return Status<PageError>(PageError::GuestMismatch);
    }
    if ((gpa % SEHDR_PAGE_SIZE) != 0) {
        return Status<PageError>(PageError::Alignment);
    }
    if (gpa < header_.gpa_base || gpa + SEHDR_PAGE_SIZE > header_.gpa_limit) {
        return Status<PageError>(PageError::AddressBounds);
    }
    if (generation == 0) {
        return Status<PageError>(PageError::GenerationZero);
    }

    const std::array<uint8_t, GCM_IV_SIZE> nonce =
        derive_page_nonce(header_.iv, header_.gpa_base, gpa, generation);
    const ByteBuffer aad =
        encode_page_aad(guest_id, gpa, generation, hpfn);
    Aes256Gcm gcm(key_it->second);
    if (!gcm.open(ByteSpan(nonce), ByteSpan(aad), ciphertext, tag,
                  plaintext_out)) {
        return Status<PageError>(PageError::TagMismatch);
    }
    if (plaintext_out.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    return Status<PageError>(PageError::Ok);
}

Status<PageError> PageArbiter::import_page(const PageImportRequest& request) {
    if (request.hpfn >= frames_.size()) {
        return Status<PageError>(PageError::UnknownFrame);
    }
    Frame& frame = frames_[request.hpfn];
    if (frame.state != FrameState::Host) {
        return Status<PageError>(PageError::FrameAlreadyBound);
    }
    if (request.tag == nullptr) {
        return Status<PageError>(PageError::CorruptRecord);
    }

    auto alias_it = gpa_to_hpfn_.find(request.gpa);
    if (alias_it != gpa_to_hpfn_.end() &&
        alias_it->second != request.hpfn) {
        return Status<PageError>(PageError::GuestAddressAlias);
    }

    ByteBuffer plaintext;
    Status<PageError> verified = verify_page_record(
        request.hpfn, request.guest_id, request.gpa, request.generation,
        request.slot_id, request.ciphertext, *request.tag, plaintext);
    if (!verified.ok()) return verified;

    frame.state = FrameState::Secure;
    frame.guest_id = request.guest_id;
    frame.gpa = request.gpa;
    frame.generation = request.generation;
    frame.slot_id = request.slot_id;
    frame.ciphertext.assign(request.ciphertext.data(),
                            request.ciphertext.data() +
                                request.ciphertext.size());
    frame.tag = *request.tag;
    std::memcpy(frame.plain.data(), plaintext.data(), SEHDR_PAGE_SIZE);
    gpa_to_hpfn_.emplace(request.gpa, request.hpfn);
    return Status<PageError>(PageError::Ok);
}

Status<PageError> PageArbiter::share_page(uint32_t hpfn) {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    Frame& frame = frames_[hpfn];
    if (frame.state != FrameState::Secure) {
        return Status<PageError>(PageError::InvalidTransition);
    }
    frame.state = FrameState::Shared;  // explicit host sharing grant
    return Status<PageError>(PageError::Ok);
}

Status<PageError> PageArbiter::unshare_page(uint32_t hpfn) {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    Frame& frame = frames_[hpfn];
    if (frame.state != FrameState::Shared) {
        return Status<PageError>(PageError::InvalidTransition);
    }
    frame.state = FrameState::Secure;
    return Status<PageError>(PageError::Ok);
}

Status<PageError> PageArbiter::host_read(uint32_t hpfn,
                                         MutableByteSpan out) const {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    const Frame& frame = frames_[hpfn];
    if (out.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    switch (frame.state) {
        case FrameState::Host:
        case FrameState::Shared:
            std::memcpy(out.data(), frame.plain.data(), SEHDR_PAGE_SIZE);
            return Status<PageError>(PageError::Ok);
        case FrameState::Secure:
            return Status<PageError>(PageError::HostAccessDenied);
        case FrameState::Swapped:
            return Status<PageError>(PageError::FrameNotResident);
    }
    return Status<PageError>(PageError::InvalidTransition);
}

Status<PageError> PageArbiter::host_write(uint32_t hpfn, ByteSpan input) {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    Frame& frame = frames_[hpfn];
    if (input.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    switch (frame.state) {
        case FrameState::Host:
        case FrameState::Shared:
            std::memcpy(frame.plain.data(), input.data(), SEHDR_PAGE_SIZE);
            return Status<PageError>(PageError::Ok);
        case FrameState::Secure:
            return Status<PageError>(PageError::HostAccessDenied);
        case FrameState::Swapped:
            return Status<PageError>(PageError::FrameNotResident);
    }
    return Status<PageError>(PageError::InvalidTransition);
}

Status<PageError> PageArbiter::guest_read(uint32_t hpfn,
                                          MutableByteSpan out) const {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    const Frame& frame = frames_[hpfn];
    if (out.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    if (frame.state == FrameState::Secure || frame.state == FrameState::Shared) {
        std::memcpy(out.data(), frame.plain.data(), SEHDR_PAGE_SIZE);
        return Status<PageError>(PageError::Ok);
    }
    if (frame.state == FrameState::Swapped) {
        return Status<PageError>(PageError::FrameNotResident);
    }
    return Status<PageError>(PageError::InvalidTransition);
}

Status<PageError> PageArbiter::guest_write(uint32_t hpfn, ByteSpan input) {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    Frame& frame = frames_[hpfn];
    if (input.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::PayloadSize);
    }
    if (frame.state == FrameState::Secure || frame.state == FrameState::Shared) {
        std::memcpy(frame.plain.data(), input.data(), SEHDR_PAGE_SIZE);
        return Status<PageError>(PageError::Ok);
    }
    if (frame.state == FrameState::Swapped) {
        return Status<PageError>(PageError::FrameNotResident);
    }
    return Status<PageError>(PageError::InvalidTransition);
}

Result<SwapRecord, PageError> PageArbiter::swap_out(uint32_t hpfn) {
    if (hpfn >= frames_.size()) {
        return Result<SwapRecord, PageError>(PageError::UnknownFrame);
    }
    Frame& frame = frames_[hpfn];
    if (frame.state != FrameState::Secure) {
        return Result<SwapRecord, PageError>(PageError::InvalidTransition);
    }
    if (frame.generation == std::numeric_limits<uint64_t>::max()) {
        return Result<SwapRecord, PageError>(PageError::StaleGeneration);
    }

    const uint64_t new_generation = frame.generation + 1;
    const std::array<uint8_t, GCM_IV_SIZE> nonce =
        derive_page_nonce(header_.iv, header_.gpa_base, frame.gpa,
                          new_generation);
    const ByteBuffer aad =
        encode_page_aad(frame.guest_id, frame.gpa, new_generation, hpfn);
    auto key_it = slot_keys_.find(frame.slot_id);
    if (key_it == slot_keys_.end()) {
        return Result<SwapRecord, PageError>(PageError::UnknownKeySlot);
    }

    Aes256Gcm gcm(key_it->second);
    GcmSealed sealed;
    const ByteSpan plain_span(frame.plain.data(), SEHDR_PAGE_SIZE);
    if (!gcm.seal(ByteSpan(nonce), ByteSpan(aad), plain_span, sealed)) {
        return Result<SwapRecord, PageError>(PageError::CorruptRecord);
    }

    SwapRecord record;
    record.hpfn = hpfn;
    record.guest_id = frame.guest_id;
    record.gpa = frame.gpa;
    record.generation = new_generation;
    record.slot_id = frame.slot_id;
    record.ciphertext = std::move(sealed.ciphertext);
    record.tag = sealed.tag;

    frame.generation = new_generation;
    frame.ciphertext = record.ciphertext;
    frame.tag = record.tag;
    frame.plain.fill(0);  // secure plaintext leaves resident memory
    frame.state = FrameState::Swapped;

    journal_.push_back(record);
    return Result<SwapRecord, PageError>(record);
}

Status<PageError> PageArbiter::swap_in(const SwapRecord& record) {
    if (record.hpfn >= frames_.size()) {
        return Status<PageError>(PageError::UnknownFrame);
    }
    Frame& frame = frames_[record.hpfn];
    if (frame.state != FrameState::Swapped) {
        return Status<PageError>(PageError::InvalidTransition);
    }
    if (record.ciphertext.size() != SEHDR_PAGE_SIZE) {
        return Status<PageError>(PageError::CorruptRecord);
    }
    if (record.guest_id != frame.guest_id || record.gpa != frame.gpa ||
        record.slot_id != frame.slot_id) {
        return Status<PageError>(PageError::SwapRecordMismatch);
    }
    // Rollback/replay gate: the record generation must equal the generation
    // of the most recent swap-out for this frame. An older captured swap
    // record (rollback) or a replayed record from a previous cycle is rejected.
    if (record.generation != frame.generation) {
        return Status<PageError>(PageError::StaleGeneration);
    }

    ByteBuffer plaintext;
    Status<PageError> verified = verify_page_record(
        record.hpfn, record.guest_id, record.gpa, record.generation,
        record.slot_id, ByteSpan(record.ciphertext), record.tag, plaintext);
    if (!verified.ok()) return verified;

    std::memcpy(frame.plain.data(), plaintext.data(), SEHDR_PAGE_SIZE);
    frame.ciphertext = record.ciphertext;
    frame.tag = record.tag;
    frame.state = FrameState::Secure;
    return Status<PageError>(PageError::Ok);
}

Status<PageError> PageArbiter::release_frame(uint32_t hpfn) {
    if (hpfn >= frames_.size()) return Status<PageError>(PageError::UnknownFrame);
    Frame& frame = frames_[hpfn];
    if (frame.state != FrameState::Host) {
        gpa_to_hpfn_.erase(frame.gpa);
    }
    frame = Frame{};
    return Status<PageError>(PageError::Ok);
}

}  // namespace protvirt
