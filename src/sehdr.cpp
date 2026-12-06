#include "protvirt/sehdr.hpp"

#include <cstring>

namespace protvirt {

const char* sehdr_error_message(SehdrError error) {
    switch (error) {
        case SehdrError::Ok: return "ok";
        case SehdrError::Truncated: return "SEHDR blob is truncated";
        case SehdrError::BadMagic: return "SEHDR magic mismatch";
        case SehdrError::UnsupportedVersion: return "unsupported SEHDR version";
        case SehdrError::BadHeaderLength: return "SEHDR header_len inconsistent";
        case SehdrError::BadSlotCount: return "SEHDR key slot count out of range";
        case SehdrError::DuplicateSlotId: return "duplicate key slot id";
        case SehdrError::ReservedBitsSet: return "reserved control flag bits or field are nonzero";
        case SehdrError::BadSlotFlag: return "key slot flags or reserved bytes invalid";
        case SehdrError::BadPageShift: return "unsupported page shift (expected 4 KiB)";
        case SehdrError::AddressAlignment: return "guest physical address not 4 KiB aligned";
        case SehdrError::AddressBounds: return "guest address window empty or inverted";
        case SehdrError::BadPayloadLength: return "payload length is not a positive 4 KiB multiple";
        case SehdrError::BadPayloadOffset: return "payload offset overlaps the header/tag";
        case SehdrError::BadIvLength: return "GCM IV must be 12 bytes";
        case SehdrError::AuthTagMismatch: return "SEHDR GCM authentication tag mismatch (header tampered)";
        case SehdrError::DebugUnauthorized: return "PCF_DEBUG set without host debug authorization";
        case SehdrError::HeaderReplayed: return "SEHDR header replay detected (epoch already accepted)";
        case SehdrError::StaleEpoch: return "SEHDR epoch is older than the last accepted epoch";
        case SehdrError::PayloadDigestMismatch: return "SHA-512 payload digest mismatch";
        case SehdrError::BuildError: return "invalid SEHDR build parameters";
    }
    return "unknown SEHDR error";
}

SehdrError ReplayGuard::observe(uint64_t guest_id, uint64_t epoch) {
    if (epoch == 0) return SehdrError::StaleEpoch;
    auto it = last_epoch_.find(guest_id);
    if (it == last_epoch_.end()) {
        last_epoch_.emplace(guest_id, epoch);
        return SehdrError::Ok;
    }
    const uint64_t last = it->second;
    if (epoch == last) return SehdrError::HeaderReplayed;
    if (epoch < last) return SehdrError::StaleEpoch;
    it->second = epoch;
    return SehdrError::Ok;
}

void ReplayGuard::reset() { last_epoch_.clear(); }

uint64_t ReplayGuard::last_epoch(uint64_t guest_id) const {
    auto it = last_epoch_.find(guest_id);
    return it == last_epoch_.end() ? 0 : it->second;
}

namespace {

void encode_fixed(const SehdrHeader& header, uint8_t* out) {
    be_store64(out + 0, SEHDR_MAGIC);
    be_store32(out + 8, header.version);
    be_store32(out + 12, header.header_len);
    be_store32(out + 16, header.pcf);
    be_store32(out + 20, header.scf);
    be_store32(out + 24, header.reserved);
    be_store32(out + 28, header.slot_count);
    be_store64(out + 32, header.guest_id);
    be_store64(out + 40, header.epoch);
    std::memcpy(out + 48, header.iv.data(), GCM_IV_SIZE);
    be_store32(out + 60, header.page_shift);
    be_store64(out + 64, header.gpa_base);
    be_store64(out + 72, header.gpa_limit);
    be_store64(out + 80, header.payload_offset);
    be_store64(out + 88, header.payload_len);
    std::memcpy(out + 96, header.payload_sha512.data(), SHA512_DIGEST_SIZE);
}

void encode_slot(const KeySlot& slot, uint8_t* out) {
    be_store32(out + 0, slot.slot_id);
    be_store32(out + 4, slot.flags);
    std::memcpy(out + 8, slot.key.data(), AES256_KEY_SIZE);
    std::memset(out + 40, 0, 24);  // reserved
}

}  // namespace

Result<SehdrHeader, SehdrError> decode_sehdr_region(ByteSpan region) {
    if (region.size() < SEHDR_FIXED_SIZE) {
        return Result<SehdrHeader, SehdrError>(SehdrError::Truncated);
    }

    if (be_load64(region.data() + 0) != SEHDR_MAGIC) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadMagic);
    }

    SehdrHeader header;
    header.version = be_load32(region.data() + 8);
    if (header.version != SEHDR_VERSION) {
        return Result<SehdrHeader, SehdrError>(SehdrError::UnsupportedVersion);
    }

    header.header_len = be_load32(region.data() + 12);
    if (header.header_len != region.size() ||
        header.header_len < SEHDR_FIXED_SIZE ||
        (header.header_len - SEHDR_FIXED_SIZE) % KEY_SLOT_WIRE_SIZE != 0) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadHeaderLength);
    }

    header.pcf = be_load32(region.data() + 16);
    header.scf = be_load32(region.data() + 20);
    header.reserved = be_load32(region.data() + 24);
    header.slot_count = be_load32(region.data() + 28);
    header.guest_id = be_load64(region.data() + 32);
    header.epoch = be_load64(region.data() + 40);
    std::memcpy(header.iv.data(), region.data() + 48, GCM_IV_SIZE);
    header.page_shift = be_load32(region.data() + 60);
    header.gpa_base = be_load64(region.data() + 64);
    header.gpa_limit = be_load64(region.data() + 72);
    header.payload_offset = be_load64(region.data() + 80);
    header.payload_len = be_load64(region.data() + 88);
    std::memcpy(header.payload_sha512.data(), region.data() + 96,
                SHA512_DIGEST_SIZE);

    if (header.reserved != 0) {
        return Result<SehdrHeader, SehdrError>(SehdrError::ReservedBitsSet);
    }
    if ((header.pcf & ~PCF_VALID_MASK) != 0 ||
        (header.scf & ~SCF_VALID_MASK) != 0) {
        return Result<SehdrHeader, SehdrError>(SehdrError::ReservedBitsSet);
    }
    if (header.page_shift != SEHDR_PAGE_SHIFT) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadPageShift);
    }

    const uint32_t expected_slots =
        static_cast<uint32_t>((header.header_len - SEHDR_FIXED_SIZE) /
                              KEY_SLOT_WIRE_SIZE);
    if (header.slot_count != expected_slots || header.slot_count == 0 ||
        header.slot_count > MAX_KEY_SLOTS) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadSlotCount);
    }

    if ((header.gpa_base % SEHDR_PAGE_SIZE) != 0 ||
        (header.gpa_limit % SEHDR_PAGE_SIZE) != 0) {
        return Result<SehdrHeader, SehdrError>(SehdrError::AddressAlignment);
    }
    if (header.gpa_limit <= header.gpa_base) {
        return Result<SehdrHeader, SehdrError>(SehdrError::AddressBounds);
    }

    if (header.payload_len == 0 ||
        (header.payload_len % SEHDR_PAGE_SIZE) != 0) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadPayloadLength);
    }
    if (header.payload_offset <
        static_cast<uint64_t>(header.header_len + SEHDR_TAG_SIZE)) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadPayloadOffset);
    }

    header.slots.reserve(header.slot_count);
    std::vector<uint32_t> seen_slot_ids;
    seen_slot_ids.reserve(header.slot_count);
    for (uint32_t i = 0; i < header.slot_count; ++i) {
        const uint8_t* slot_ptr =
            region.data() + SEHDR_FIXED_SLOT_OFFSET + i * KEY_SLOT_WIRE_SIZE;
        KeySlot slot;
        slot.slot_id = be_load32(slot_ptr + 0);
        slot.flags = be_load32(slot_ptr + 4);
        if ((slot.flags & ~KEY_SLOT_VALID_MASK) != 0) {
            return Result<SehdrHeader, SehdrError>(SehdrError::BadSlotFlag);
        }
        bool reserved_zero = true;
        for (std::size_t b = 40; b < KEY_SLOT_WIRE_SIZE; ++b) {
            if (slot_ptr[b] != 0) { reserved_zero = false; break; }
        }
        if (!reserved_zero) {
            return Result<SehdrHeader, SehdrError>(SehdrError::BadSlotFlag);
        }
        for (uint32_t seen : seen_slot_ids) {
            if (seen == slot.slot_id) {
                return Result<SehdrHeader, SehdrError>(
                    SehdrError::DuplicateSlotId);
            }
        }
        seen_slot_ids.push_back(slot.slot_id);
        std::memcpy(slot.key.data(), slot_ptr + 8, AES256_KEY_SIZE);
        header.slots.push_back(std::move(slot));
    }

    return Result<SehdrHeader, SehdrError>(std::move(header));
}

SehdrVerifier::SehdrVerifier(Aes256KeyBytes header_key,
                             ReplayGuard& replay_guard)
    : header_key_(header_key), replay_guard_(replay_guard) {}

Result<SehdrHeader, SehdrError> SehdrVerifier::verify(
    ByteSpan blob, const VerifyPolicy& policy) {
    if (blob.size() < SEHDR_FIXED_SIZE + SEHDR_TAG_SIZE) {
        return Result<SehdrHeader, SehdrError>(SehdrError::Truncated);
    }

    const uint32_t header_len = be_load32(blob.data() + 12);
    if (header_len < SEHDR_FIXED_SIZE ||
        static_cast<std::size_t>(header_len) + SEHDR_TAG_SIZE > blob.size()) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadHeaderLength);
    }

    ByteSpan region = blob.subspan(0, header_len);
    Result<SehdrHeader, SehdrError> decoded = decode_sehdr_region(region);
    if (!decoded.ok()) {
        return Result<SehdrHeader, SehdrError>(decoded.error());
    }
    SehdrHeader header = decoded.take_value();

    ByteSpan supplied_tag = blob.subspan(header_len, SEHDR_TAG_SIZE);

    // Header authentication: AES-256-GCM with empty plaintext, the whole
    // authenticated region as AAD and the header IV as nonce (GMAC-style).
    Aes256Gcm gcm(header_key_);
    GcmSealed sealed;
    bool sealed_ok = gcm.seal(ByteSpan(header.iv), ByteSpan(region),
                             ByteSpan{}, sealed);
    if (!sealed_ok) {
        return Result<SehdrHeader, SehdrError>(SehdrError::BadIvLength);
    }
    if (!constant_time_equal(sealed.tag.data(), supplied_tag.data(),
                              SEHDR_TAG_SIZE)) {
        return Result<SehdrHeader, SehdrError>(SehdrError::AuthTagMismatch);
    }

    // Privilege gate: the debug flag is a host policy decision, never a
    // self-asserted header capability.
    if ((header.pcf & PCF_DEBUG) != 0 && !policy.debug_authorized) {
        return Result<SehdrHeader, SehdrError>(SehdrError::DebugUnauthorized);
    }

    if (policy.enforce_replay) {
        SehdrError replay_error =
            replay_guard_.observe(header.guest_id, header.epoch);
        if (replay_error != SehdrError::Ok) {
            return Result<SehdrHeader, SehdrError>(replay_error);
        }
    }

    return Result<SehdrHeader, SehdrError>(std::move(header));
}

Status<SehdrError> SehdrVerifier::verify_payload_digest(
    const SehdrHeader& header, ByteSpan payload) {
    std::array<uint8_t, SHA512_DIGEST_SIZE> digest =
        Sha512::hash(payload);
    if (!constant_time_equal(digest.data(), header.payload_sha512.data(),
                             SHA512_DIGEST_SIZE)) {
        return Status<SehdrError>(SehdrError::PayloadDigestMismatch);
    }
    return Status<SehdrError>(SehdrError::Ok);
}

std::array<uint8_t, SHA512_DIGEST_SIZE> sehdr_payload_digest(
    ByteSpan payload) {
    return Sha512::hash(payload);
}

Result<ByteBuffer, SehdrError> build_sehdr(const SehdrBuildParams& params,
                                           const Aes256KeyBytes& header_key) {
    if (params.slots.empty() || params.slots.size() > MAX_KEY_SLOTS) {
        return Result<ByteBuffer, SehdrError>(SehdrError::BadSlotCount);
    }
    if ((params.pcf & ~PCF_VALID_MASK) != 0 ||
        (params.scf & ~SCF_VALID_MASK) != 0) {
        return Result<ByteBuffer, SehdrError>(SehdrError::ReservedBitsSet);
    }
    if (params.epoch == 0 || params.gpa_limit <= params.gpa_base) {
        return Result<ByteBuffer, SehdrError>(SehdrError::AddressBounds);
    }
    if ((params.gpa_base % SEHDR_PAGE_SIZE) != 0 ||
        (params.gpa_limit % SEHDR_PAGE_SIZE) != 0) {
        return Result<ByteBuffer, SehdrError>(SehdrError::AddressAlignment);
    }
    if (params.payload_len == 0 ||
        (params.payload_len % SEHDR_PAGE_SIZE) != 0) {
        return Result<ByteBuffer, SehdrError>(SehdrError::BadPayloadLength);
    }
    std::vector<uint32_t> ids;
    ids.reserve(params.slots.size());
    for (const KeySlot& slot : params.slots) {
        if ((slot.flags & ~KEY_SLOT_VALID_MASK) != 0) {
            return Result<ByteBuffer, SehdrError>(SehdrError::BadSlotFlag);
        }
        for (uint32_t id : ids) {
            if (id == slot.slot_id) {
                return Result<ByteBuffer, SehdrError>(
                    SehdrError::DuplicateSlotId);
            }
        }
        ids.push_back(slot.slot_id);
    }

    SehdrHeader header;
    header.version = SEHDR_VERSION;
    header.header_len =
        static_cast<uint32_t>(SEHDR_FIXED_SIZE +
                              params.slots.size() * KEY_SLOT_WIRE_SIZE);
    header.pcf = params.pcf;
    header.scf = params.scf;
    header.reserved = 0;
    header.slot_count = static_cast<uint32_t>(params.slots.size());
    header.guest_id = params.guest_id;
    header.epoch = params.epoch;
    header.iv = params.iv;
    header.page_shift = SEHDR_PAGE_SHIFT;
    header.gpa_base = params.gpa_base;
    header.gpa_limit = params.gpa_limit;
    header.payload_offset =
        static_cast<uint64_t>(header.header_len + SEHDR_TAG_SIZE);
    header.payload_len = params.payload_len;
    header.payload_sha512 = params.payload_sha512;
    header.slots = params.slots;

    ByteBuffer blob(header.header_len + SEHDR_TAG_SIZE, 0);
    encode_fixed(header, blob.data());
    for (std::size_t i = 0; i < header.slots.size(); ++i) {
        encode_slot(header.slots[i],
                    blob.data() + SEHDR_FIXED_SLOT_OFFSET +
                        i * KEY_SLOT_WIRE_SIZE);
    }

    ByteSpan region(blob.data(), header.header_len);
    Aes256Gcm gcm(header_key);
    GcmSealed sealed;
    if (!gcm.seal(ByteSpan(header.iv), region, ByteSpan{}, sealed)) {
        return Result<ByteBuffer, SehdrError>(SehdrError::BadIvLength);
    }
    std::memcpy(blob.data() + header.header_len, sealed.tag.data(),
                SEHDR_TAG_SIZE);
    return Result<ByteBuffer, SehdrError>(std::move(blob));
}

}  // namespace protvirt
