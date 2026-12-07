#include "frame.h"

#include <cstring>

namespace sscp {

Status validate_header(const std::uint8_t* frame, std::size_t n,
                       std::uint16_t max_payload_length, RawFrame* out) {
    if (frame == nullptr || n < HEADER_SIZE) {
        return Status::BAD_TRUNCATED_FRAME;
    }
    RawFrame f;
    f.sync = load_be16(frame + 0);
    if (f.sync != SYNC_WORD) {
        return Status::BAD_SYNC;
    }
    f.version = frame[2];
    if (f.version != PROTOCOL_VERSION) {
        return Status::BAD_VERSION;
    }
    f.flags = frame[3];
    if ((f.flags & FLAG_RESERVED_MASK) != 0) {
        return Status::BAD_RESERVED_BITS;
    }
    if (flag_encrypt(f.flags) && flag_auth_only(f.flags)) {
        return Status::BAD_FLAGS;
    }
    f.session_id = load_be16(frame + 4);
    f.key_id = load_be16(frame + 6);
    f.sequence = load_be32(frame + 8);
    f.payload_len = load_be16(frame + 12);
    f.tag = frame + 14;

    if (f.payload_len > max_payload_length) {
        return Status::BAD_PAYLOAD_TOO_LARGE;
    }
    if (n != HEADER_SIZE + static_cast<std::size_t>(f.payload_len)) {
        return Status::BAD_LENGTH;
    }
    f.payload = frame + HEADER_SIZE;
    *out = f;
    return Status::OK;
}

Bytes build_header(std::uint8_t flags, std::uint16_t session_id,
                   std::uint16_t key_id, std::uint32_t sequence,
                   std::uint16_t payload_len) {
    Bytes h(HEADER_SIZE, 0);
    store_be16(h.data() + 0, SYNC_WORD);
    h[2] = PROTOCOL_VERSION;
    h[3] = static_cast<std::uint8_t>(flags & FLAG_POLICY_MASK);
    store_be16(h.data() + 4, session_id);
    store_be16(h.data() + 6, key_id);
    store_be32(h.data() + 8, sequence);
    store_be16(h.data() + 12, payload_len);
    // bytes 14..29 remain zero (tag placeholder / AAD).
    return h;
}

void make_iv(std::uint16_t session_id, std::uint16_t key_id,
             std::uint8_t direction, std::uint32_t sequence,
             std::uint8_t iv[12]) {
    store_be16(iv + 0, session_id);
    store_be16(iv + 2, key_id);
    iv[4] = direction;
    store_be32(iv + 5, sequence);
    iv[9] = 0;
    iv[10] = 0;
    iv[11] = 0;
}

void aad_from_header(const std::uint8_t header[30], std::uint8_t aad[30]) {
    std::memcpy(aad, header, HEADER_SIZE);
    std::memset(aad + 14, 0, TAG_SIZE);
}

} // namespace sscp
