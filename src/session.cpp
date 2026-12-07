#include "session.h"

#include <chrono>
#include <cstring>
#include <random>

#include "crypto/aes.h"
#include "crypto/gcm.h"
#include "crypto/hmac_sha256.h"
#include "crypto/hkdf.h"

namespace sscp {

// ---------------------------------------------------------------------------
// Default entropy / clock.
// ---------------------------------------------------------------------------
bool DefaultRng::random(std::uint8_t* out, std::size_t n) {
    try {
        std::random_device rd;
        std::uniform_int_distribution<int> dist(0, 255);
        for (std::size_t i = 0; i < n; ++i) {
            out[i] = static_cast<std::uint8_t>(dist(rd));
        }
        return true;
    } catch (...) {
        return false;
    }
}

std::uint64_t SteadyClock::now_ms() const {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

const char* status_name(Status s) noexcept {
    switch (s) {
    case Status::OK: return "OK";
    case Status::OK_FRAGMENT_PENDING: return "OK_FRAGMENT_PENDING";
    case Status::OK_HANDSHAKE_RESPONSE: return "OK_HANDSHAKE_RESPONSE";
    case Status::OK_KEY_UPDATE_EMITTED: return "OK_KEY_UPDATE_EMITTED";
    case Status::BAD_STATE: return "BAD_STATE";
    case Status::BAD_ARGUMENT: return "BAD_ARGUMENT";
    case Status::BAD_SYNC: return "BAD_SYNC";
    case Status::BAD_VERSION: return "BAD_VERSION";
    case Status::BAD_RESERVED_BITS: return "BAD_RESERVED_BITS";
    case Status::BAD_FLAGS: return "BAD_FLAGS";
    case Status::BAD_LENGTH: return "BAD_LENGTH";
    case Status::BAD_TRUNCATED_FRAME: return "BAD_TRUNCATED_FRAME";
    case Status::BAD_PAYLOAD_TOO_LARGE: return "BAD_PAYLOAD_TOO_LARGE";
    case Status::BAD_FRAGMENT_OVERLAP: return "BAD_FRAGMENT_OVERLAP";
    case Status::BAD_FRAGMENT_RANGE: return "BAD_FRAGMENT_RANGE";
    case Status::REASSEMBLY_TIMEOUT: return "REASSEMBLY_TIMEOUT";
    case Status::UNKNOWN_SESSION: return "UNKNOWN_SESSION";
    case Status::UNKNOWN_KEY_ID: return "UNKNOWN_KEY_ID";
    case Status::REPLAY_DETECTED: return "REPLAY_DETECTED";
    case Status::SEQUENCE_EXHAUSTED: return "SEQUENCE_EXHAUSTED";
    case Status::TAG_MISMATCH: return "TAG_MISMATCH";
    case Status::HANDSHAKE_FAILED: return "HANDSHAKE_FAILED";
    case Status::DOWNGRADE_DETECTED: return "DOWNGRADE_DETECTED";
    case Status::REFLECTED_DIRECTION: return "REFLECTED_DIRECTION";
    case Status::RNG_FAILURE: return "RNG_FAILURE";
    case Status::BUFFER_TOO_SMALL: return "BUFFER_TOO_SMALL";
    case Status::INTERNAL_ERROR: return "INTERNAL_ERROR";
    }
    return "UNKNOWN";
}

// HKDF info labels keep direction-isolated derivation unambiguous.
static const std::uint8_t LABEL_SALT[] = {'S', 'S', 'C', 'P', '-',
                                          'v', '1', 0x00};
static const std::uint8_t INFO_HS[] = {'S', 'S', 'C', 'P', '-', 'H', 'S'};
static const std::uint8_t INFO_C2S[] = {'S', 'S', 'C', 'P', '-',
                                        'C', '2', 'S'};
static const std::uint8_t INFO_S2C[] = {'S', 'S', 'C', 'P', '-',
                                        'S', '2', 'C'};
static const std::uint8_t INFO_ROT_C2S[] = {'S', 'S', 'C', 'P', '-', 'R',
                                            'O', 'T', '-', 'C', '2', 'S'};
static const std::uint8_t INFO_ROT_S2C[] = {'S', 'S', 'C', 'P', '-', 'R',
                                            'O', 'T', '-', 'S', '2', 'C'};

static void hkdf_wrap(const std::uint8_t* salt, std::size_t salt_len,
                      const std::uint8_t* ikm, std::size_t ikm_len,
                      const std::uint8_t* info, std::size_t info_len,
                      std::uint8_t* out, std::size_t out_len) {
    if (!hkdf_sha256(salt, salt_len, ikm, ikm_len, info, info_len, out,
                     out_len)) {
        // Only reachable on programmer error given fixed lengths.
        std::memset(out, 0, out_len);
    }
}

SessionImpl::SessionImpl(const SessionConfig& cfg, IRng* rng, IClock* clock,
                         bool owns_rng, bool owns_clock)
    : config_(cfg),
      rng_(rng),
      clock_(clock),
      owns_rng_(owns_rng),
      owns_clock_(owns_clock),
      reassembler_(cfg.max_message_size, cfg.max_fragments,
                   cfg.reassembly_timeout_ms, clock_) {}

SessionImpl::~SessionImpl() {
    close();
    if (owns_rng_) {
        delete rng_;
    }
    if (owns_clock_) {
        delete clock_;
    }
}

bool SessionImpl::rng_bytes(std::uint8_t* out, std::size_t n) {
    if (rng_ == nullptr || !rng_->random(out, n)) {
        return false;
    }
    return true;
}

std::uint64_t SessionImpl::now_ms() const {
    return clock_ == nullptr ? 0 : clock_->now_ms();
}

void SessionImpl::build_iv_for_slot(std::uint16_t key_id,
                                    std::uint8_t direction,
                                    std::uint32_t seq,
                                    std::uint8_t iv[12]) const {
    make_iv(config_.session_id, key_id, direction, seq, iv);
}

// Seal plaintext into a full wire frame under tx_cur_.
Status SessionImpl::seal_frame(std::uint8_t flags, std::uint16_t key_id,
                               const std::uint8_t* pt, std::size_t pt_len,
                               Bytes& wire) {
    if (pt_len > MAX_16) {
        return Status::BAD_PAYLOAD_TOO_LARGE;
    }
    if (tx_seq_ >= SEQ_MAX) {
        return Status::SEQUENCE_EXHAUSTED;
    }
    std::uint32_t seq = ++tx_seq_;
    wire = build_header(flags, config_.session_id, key_id, seq,
                        static_cast<std::uint16_t>(pt_len));
    wire.resize(HEADER_SIZE + pt_len);

    std::uint8_t iv[IV_SIZE];
    build_iv_for_slot(key_id, self_direction(), seq, iv);
    std::uint8_t aad[HEADER_SIZE];
    aad_from_header(wire.data(), aad);

    Gcm gcm(tx_cur_.key.data());
    std::uint8_t* payload = wire.data() + HEADER_SIZE;
    if (flag_auth_only(flags)) {
        std::memcpy(payload, pt, pt_len);
        gcm.auth_tag(iv, aad, sizeof(aad), pt, pt_len, wire.data() + 14);
    } else {
        gcm.encrypt(iv, aad, sizeof(aad), pt, pt_len, payload,
                    wire.data() + 14);
    }
    secure_zero(iv, sizeof(iv));
    secure_zero(aad, sizeof(aad));
    return Status::OK;
}

// Authenticate + decrypt an inbound frame. Direction binding in the IV makes
// a reflected cross-direction tag fail verification here.
Status SessionImpl::open_frame(const RawFrame& f,
                               const std::uint8_t* frame, Bytes& pt) {
    if (f.session_id != config_.session_id) {
        return Status::UNKNOWN_SESSION;
    }
    if (f.sequence == SEQ_MAX) {
        return Status::SEQUENCE_EXHAUSTED;
    }
    if (f.sequence <= rx_seq_high_) {
        return Status::REPLAY_DETECTED;
    }

    const KeySlot* slot = nullptr;
    if (rx_cur_.valid && f.key_id == rx_cur_.key_id) {
        slot = &rx_cur_;
    } else if (rx_old_.valid && f.key_id == rx_old_.key_id) {
        slot = &rx_old_;
    } else {
        return Status::UNKNOWN_KEY_ID;
    }

    std::uint8_t iv[IV_SIZE];
    build_iv_for_slot(f.key_id, peer_direction(), f.sequence, iv);
    std::uint8_t aad[HEADER_SIZE];
    aad_from_header(frame, aad);

    pt.assign(f.payload_len, 0);
    Gcm gcm(slot->key.data());
    bool ok = false;
    if (flag_auth_only(f.flags)) {
        ok = gcm.auth_verify(iv, aad, sizeof(aad), f.payload, f.payload_len,
                             f.tag);
        if (ok) {
            std::memcpy(pt.data(), f.payload, f.payload_len);
        }
    } else {
        ok = gcm.decrypt(iv, aad, sizeof(aad), f.payload, f.payload_len,
                         f.tag, pt.data());
    }
    secure_zero(iv, sizeof(iv));
    secure_zero(aad, sizeof(aad));
    if (!ok) {
        secure_zero(pt.data(), pt.size());
        pt.clear();
        return Status::TAG_MISMATCH;
    }

    // Commit the anti-replay high-water mark only after authentication.
    rx_seq_high_ = f.sequence;
    return Status::OK;
}

// ---------------------------------------------------------------------------
// Handshake
//
//   initiator -> responder : CLIENT_HELLO  (16B nonce C, plaintext)
//   responder -> initiator : SERVER_HELLO  (nonce S, HS-key GCM protected)
//   initiator -> responder : FINISHED      (transcript HMAC, session key)
//
// The responder's hello is protected by a handshake key HKDF(PSK, nonce C)
// so an on-path attacker without the PSK cannot forge it. The final message
// proves both sides derived identical direction-isolated session keys.
// ---------------------------------------------------------------------------

Status SessionImpl::start_handshake(const FrameSink& sink) {
    if (state_ != Session::State::IDLE) {
        return Status::BAD_STATE;
    }
    if (config_.psk.size() < 16 || config_.psk.size() > 32) {
        return Status::BAD_ARGUMENT;
    }
    if (!rng_bytes(nonce_c_.data(), nonce_c_.size())) {
        return Status::RNG_FAILURE;
    }
    state_ = Session::State::WAIT_SERVER_HELLO;
    return send_client_hello(sink);
}

Status SessionImpl::send_client_hello(const FrameSink& sink) {
    Bytes pt;
    pt.push_back(OP_CLIENT_HELLO);
    pt.insert(pt.end(), nonce_c_.begin(), nonce_c_.end());

    // Plaintext bootstrap frame: ENCRYPT/AUTH_ONLY both clear, zero tag.
    // Sequence numbering still applies so replays are bounded.
    if (tx_seq_ == SEQ_MAX) {
        return Status::SEQUENCE_EXHAUSTED;
    }
    std::uint32_t seq = ++tx_seq_;
    Bytes wire = build_header(0, config_.session_id, 0, seq,
                              static_cast<std::uint16_t>(pt.size()));
    wire.insert(wire.end(), pt.begin(), pt.end());
    sink(wire.data(), wire.size());
    return Status::OK;
}

static Bytes handshake_key(const SessionConfig& cfg,
                           const std::uint8_t nonce_c[CHALLENGE_SIZE]) {
    std::uint8_t k[KEY_SIZE];
    hkdf_wrap(cfg.psk.data(), cfg.psk.size(), nonce_c, CHALLENGE_SIZE,
              INFO_HS, sizeof(INFO_HS), k, sizeof(k));
    return Bytes(k, k + sizeof(k));
}

Status SessionImpl::handle_client_hello(const RawFrame& f,
                                        const FrameSink& sink) {
    if (state_ != Session::State::IDLE) {
        return Status::BAD_STATE;
    }
    if (f.flags != 0 || f.key_id != 0) {
        return Status::BAD_FLAGS;
    }
    if (f.payload_len != 1 + CHALLENGE_SIZE) {
        return Status::BAD_LENGTH;
    }
    if (f.payload[0] != OP_CLIENT_HELLO) {
        return Status::HANDSHAKE_FAILED;
    }
    if (f.sequence == SEQ_MAX || f.sequence == 0) {
        return f.sequence == SEQ_MAX ? Status::SEQUENCE_EXHAUSTED
                                     : Status::BAD_LENGTH;
    }
    if (f.sequence <= rx_seq_high_) {
        return Status::REPLAY_DETECTED;
    }
    std::memcpy(nonce_c_.data(), f.payload + 1, CHALLENGE_SIZE);
    rx_seq_high_ = f.sequence;

    if (!rng_bytes(nonce_s_.data(), nonce_s_.size())) {
        return Status::RNG_FAILURE;
    }
    derive_session_keys();

    Bytes pt;
    pt.push_back(OP_SERVER_HELLO);
    pt.insert(pt.end(), nonce_s_.begin(), nonce_s_.end());

    // Protected with the one-way handshake key, key id 0, peer direction.
    Bytes hs_key = handshake_key(config_, nonce_c_.data());
    if (tx_seq_ == SEQ_MAX) {
        return Status::SEQUENCE_EXHAUSTED;
    }
    std::uint32_t seq = ++tx_seq_;
    Bytes wire = build_header(FLAG_ENCRYPT, config_.session_id, 0, seq,
                              static_cast<std::uint16_t>(pt.size()));
    wire.resize(HEADER_SIZE + pt.size());
    std::uint8_t iv[IV_SIZE];
    build_iv_for_slot(0, self_direction(), seq, iv);
    std::uint8_t aad[HEADER_SIZE];
    aad_from_header(wire.data(), aad);
    Gcm gcm(hs_key.data());
    gcm.encrypt(iv, aad, sizeof(aad), pt.data(), pt.size(),
                wire.data() + HEADER_SIZE, wire.data() + 14);
    secure_zero(hs_key.data(), hs_key.size());
    secure_zero(iv, sizeof(iv));
    secure_zero(aad, sizeof(aad));
    sink(wire.data(), wire.size());
    state_ = Session::State::WAIT_FINISHED;
    return Status::OK_HANDSHAKE_RESPONSE;
}

void SessionImpl::derive_session_keys() {
    // IKM is the concatenated pair of 16-byte challenges.
    std::uint8_t ikm[2 * CHALLENGE_SIZE];
    std::memcpy(ikm, nonce_c_.data(), CHALLENGE_SIZE);
    std::memcpy(ikm + CHALLENGE_SIZE, nonce_s_.data(), CHALLENGE_SIZE);

    std::uint8_t c2s[KEY_SIZE];
    std::uint8_t s2c[KEY_SIZE];
    hkdf_wrap(LABEL_SALT, sizeof(LABEL_SALT), ikm, sizeof(ikm), INFO_C2S,
              sizeof(INFO_C2S), c2s, sizeof(c2s));
    hkdf_wrap(LABEL_SALT, sizeof(LABEL_SALT), ikm, sizeof(ikm), INFO_S2C,
              sizeof(INFO_S2C), s2c, sizeof(s2c));
    secure_zero(ikm, sizeof(ikm));

    tx_cur_.wipe();
    rx_cur_.wipe();
    tx_old_.wipe();
    rx_old_.wipe();
    tx_cur_.key_id = rx_cur_.key_id = 1;
    if (config_.initiator) {
        std::memcpy(tx_cur_.key.data(), c2s, KEY_SIZE);
        std::memcpy(rx_cur_.key.data(), s2c, KEY_SIZE);
    } else {
        std::memcpy(tx_cur_.key.data(), s2c, KEY_SIZE);
        std::memcpy(rx_cur_.key.data(), c2s, KEY_SIZE);
    }
    tx_cur_.valid = rx_cur_.valid = true;
    secure_zero(c2s, sizeof(c2s));
    secure_zero(s2c, sizeof(s2c));
}

Bytes SessionImpl::finished_mac() const {
    // Transcript binding: PSK || nonce C || nonce S.
    HmacSha256 mac(config_.psk.data(), config_.psk.size());
    mac.update(nonce_c_.data(), nonce_c_.size());
    mac.update(nonce_s_.data(), nonce_s_.size());
    std::uint8_t tag[HMAC_SIZE];
    mac.finish(tag);
    Bytes out(tag, tag + sizeof(tag));
    secure_zero(tag, sizeof(tag));
    return out;
}

Status SessionImpl::handle_server_hello(const RawFrame& f,
                                        const std::uint8_t* frame,
                                        const FrameSink& sink) {
    if (state_ != Session::State::WAIT_SERVER_HELLO) {
        return Status::BAD_STATE;
    }
    if (f.key_id != 0 || !flag_encrypt(f.flags) ||
        flag_auth_only(f.flags)) {
        return Status::BAD_FLAGS;
    }
    if (f.payload_len != 1 + CHALLENGE_SIZE) {
        return Status::BAD_LENGTH;
    }

    Bytes hs_key = handshake_key(config_, nonce_c_.data());
    std::uint8_t iv[IV_SIZE];
    build_iv_for_slot(0, peer_direction(), f.sequence, iv);
    std::uint8_t aad[HEADER_SIZE];
    aad_from_header(frame, aad);
    Bytes pt(f.payload_len);
    Gcm gcm(hs_key.data());
    bool ok = gcm.decrypt(iv, aad, sizeof(aad), f.payload, f.payload_len,
                          f.tag, pt.data());
    secure_zero(hs_key.data(), hs_key.size());
    secure_zero(iv, sizeof(iv));
    secure_zero(aad, sizeof(aad));
    if (!ok) {
        return Status::HANDSHAKE_FAILED;
    }
    if (pt[0] != OP_SERVER_HELLO) {
        return Status::HANDSHAKE_FAILED;
    }
    if (f.sequence <= rx_seq_high_) {
        return Status::REPLAY_DETECTED;
    }
    rx_seq_high_ = f.sequence;
    std::memcpy(nonce_s_.data(), pt.data() + 1, CHALLENGE_SIZE);
    derive_session_keys();

    Bytes fin;
    fin.push_back(OP_FINISHED);
    Bytes mac = finished_mac();
    fin.insert(fin.end(), mac.begin(), mac.end());
    Bytes wire;
    Status s = seal_frame(FLAG_ENCRYPT, tx_cur_.key_id, fin.data(),
                          fin.size(), wire);
    if (s != Status::OK) {
        return s;
    }
    sink(wire.data(), wire.size());
    handshake_mac_ = std::array<std::uint8_t, HMAC_SIZE>{};
    std::memcpy(handshake_mac_.data(), mac.data(), mac.size());
    state_ = Session::State::ESTABLISHED;
    return Status::OK_HANDSHAKE_RESPONSE;
}

Status SessionImpl::handle_finished(const RawFrame& f,
                                    const std::uint8_t* frame) {
    if (state_ != Session::State::WAIT_FINISHED) {
        return Status::BAD_STATE;
    }
    Bytes pt;
    Status s = open_frame(f, frame, pt);
    if (s != Status::OK) {
        return s;
    }
    if (pt.size() != 1 + HMAC_SIZE || pt[0] != OP_FINISHED) {
        return Status::HANDSHAKE_FAILED;
    }
    Bytes expected = finished_mac();
    if (!ct_equal(pt.data() + 1, expected.data(), HMAC_SIZE)) {
        return Status::HANDSHAKE_FAILED;
    }
    std::memcpy(handshake_mac_.data(), expected.data(), HMAC_SIZE);
    state_ = Session::State::ESTABLISHED;
    return Status::OK;
}

// ---------------------------------------------------------------------------
// Key lifecycle: KEY_UPDATE dual-key smooth handover.
//
// The initiator derives a fresh pair under the *current* keys using a random
// nonce, installs its new TX key immediately but keeps the old RX key so
// in-flight frames still validate. The ACK confirms the peer switched; the
// old RX slot is retired after rekey_window_frames authenticated frames.
// ---------------------------------------------------------------------------

void SessionImpl::install_new_tx_key(std::uint16_t new_id,
                                     const std::uint8_t nonce[CHALLENGE_SIZE]) {
    tx_old_ = tx_cur_;
    const std::uint8_t* info =
        config_.initiator ? INFO_ROT_C2S : INFO_ROT_S2C;
    std::uint8_t derived[KEY_SIZE];
    hkdf_wrap(tx_old_.key.data(), KEY_SIZE, nonce, CHALLENGE_SIZE, info,
              12, derived, sizeof(derived));
    tx_cur_.key.fill(0);
    std::memcpy(tx_cur_.key.data(), derived, KEY_SIZE);
    tx_cur_.key_id = new_id;
    tx_cur_.valid = true;
    tx_cur_.frames_used = 0;
    secure_zero(derived, sizeof(derived));
}

void SessionImpl::install_new_rx_key(std::uint16_t new_id,
                                     const std::uint8_t nonce[CHALLENGE_SIZE]) {
    rx_old_ = rx_cur_;
    const std::uint8_t* info =
        config_.initiator ? INFO_ROT_S2C : INFO_ROT_C2S;
    std::uint8_t derived[KEY_SIZE];
    hkdf_wrap(rx_old_.key.data(), KEY_SIZE, nonce, CHALLENGE_SIZE, info,
              12, derived, sizeof(derived));
    rx_cur_.key.fill(0);
    std::memcpy(rx_cur_.key.data(), derived, KEY_SIZE);
    rx_cur_.key_id = new_id;
    rx_cur_.valid = true;
    rx_cur_.frames_used = 0;
    secure_zero(derived, sizeof(derived));
}

Status SessionImpl::rotate_keys(const FrameSink& sink) {
    if (state_ != Session::State::ESTABLISHED) {
        return Status::BAD_STATE;
    }
    if (rekey_pending_ack_) {
        return Status::BAD_STATE;
    }
    if (tx_cur_.key_id == MAX_16 - 1) {
        return Status::SEQUENCE_EXHAUSTED; // key id space exhausted
    }
    std::uint8_t nonce[CHALLENGE_SIZE];
    if (!rng_bytes(nonce, sizeof(nonce))) {
        return Status::RNG_FAILURE;
    }
    std::uint16_t new_id = static_cast<std::uint16_t>(tx_cur_.key_id + 1);

    Bytes pt;
    pt.push_back(OP_KEY_UPDATE);
    pt.resize(pt.size() + 2);
    store_be16(pt.data() + 1, new_id);
    pt.insert(pt.end(), nonce, nonce + CHALLENGE_SIZE);

    // The announcement is authenticated under the CURRENT key and carries its
    // current key id; only after it is sealed do we switch the TX slot.
    Bytes wire;
    Status s = seal_frame(FLAG_ENCRYPT | FLAG_KEY_UPDATE, tx_cur_.key_id,
                          pt.data(), pt.size(), wire);
    if (s != Status::OK) {
        return s;
    }
    install_new_tx_key(new_id, nonce);
    sink(wire.data(), wire.size());
    pending_new_id_ = new_id;
    rekey_pending_ack_ = true;
    return Status::OK_KEY_UPDATE_EMITTED;
}

Status SessionImpl::handle_key_update(const RawFrame& /*f*/, const Bytes& pt,
                                      const FrameSink& sink) {
    if (state_ != Session::State::ESTABLISHED) {
        return Status::BAD_STATE;
    }
    if (pt.size() != 1 + 2 + CHALLENGE_SIZE || pt[0] != OP_KEY_UPDATE) {
        return Status::BAD_LENGTH;
    }
    std::uint16_t new_id = load_be16(pt.data() + 1);
    if (new_id <= rx_cur_.key_id || new_id == 0) {
        return Status::UNKNOWN_KEY_ID;
    }
    const std::uint8_t* nonce = pt.data() + 3;
    install_new_rx_key(new_id, nonce);

    // Answer under our current TX key (may itself be newer). The ACK echoes
    // the acknowledged id and the same nonce to bind the exchange.
    Bytes ack;
    ack.push_back(OP_KEY_UPDATE_ACK);
    ack.resize(ack.size() + 2);
    store_be16(ack.data() + 1, new_id);
    ack.insert(ack.end(), nonce, nonce + CHALLENGE_SIZE);
    Bytes wire;
    Status s = seal_frame(FLAG_ENCRYPT | FLAG_KEY_UPDATE, tx_cur_.key_id,
                          ack.data(), ack.size(), wire);
    if (s != Status::OK) {
        return s;
    }
    sink(wire.data(), wire.size());
    maybe_retire_old_rx();
    return Status::OK_HANDSHAKE_RESPONSE;
}

Status SessionImpl::handle_key_update_ack(const RawFrame& /*f*/,
                                          const Bytes& pt) {
    if (state_ != Session::State::ESTABLISHED) {
        return Status::BAD_STATE;
    }
    if (pt.size() != 1 + 2 + CHALLENGE_SIZE ||
        pt[0] != OP_KEY_UPDATE_ACK) {
        return Status::BAD_LENGTH;
    }
    std::uint16_t acked = load_be16(pt.data() + 1);
    if (!rekey_pending_ack_ || acked != pending_new_id_ ||
        acked != tx_cur_.key_id) {
        return Status::HANDSHAKE_FAILED;
    }
    rekey_pending_ack_ = false;
    pending_new_id_ = 0;
    maybe_retire_old_rx();
    return Status::OK;
}

void SessionImpl::maybe_retire_old_rx() {
    if (rx_old_.valid && rx_cur_.frames_used >= config_.rekey_window_frames) {
        rx_old_.wipe();
    }
    if (tx_old_.valid && tx_cur_.frames_used >= config_.rekey_window_frames) {
        tx_old_.wipe();
    }
}

// ---------------------------------------------------------------------------
// Application data + fragmentation
// ---------------------------------------------------------------------------

Status SessionImpl::send(const std::uint8_t* data, std::size_t n,
                         const FrameSink& sink) {
    if (state_ != Session::State::ESTABLISHED) {
        return Status::BAD_STATE;
    }
    if (data == nullptr || n == 0 || n > config_.max_message_size) {
        return Status::BAD_ARGUMENT;
    }
    const std::size_t chunk_cap = config_.max_frame_payload > FRAG_HDR_SIZE
                                      ? config_.max_frame_payload -
                                            FRAG_HDR_SIZE
                                      : 0;
    if (chunk_cap == 0) {
        return Status::BAD_ARGUMENT;
    }

    if (n <= chunk_cap) {
        Bytes pt;
        pt.push_back(OP_DATA);
        pt.insert(pt.end(), data, data + n);
        Bytes wire;
        Status s = seal_frame(FLAG_ENCRYPT, tx_cur_.key_id, pt.data(),
                              pt.size(), wire);
        if (s != Status::OK) {
            return s;
        }
        sink(wire.data(), wire.size());
        ++tx_cur_.frames_used;
        maybe_retire_old_rx();
        return Status::OK;
    }

    std::size_t off = 0;
    while (off < n) {
        std::size_t take = n - off;
        if (take > chunk_cap) {
            take = chunk_cap;
        }
        // Plaintext layout: OP_DATA || 6-byte fragment header || fragment.
        Bytes pt;
        pt.resize(1 + FRAG_HDR_SIZE + take);
        pt[0] = OP_DATA;
        store_be16(pt.data() + 1, static_cast<std::uint16_t>(n));
        store_be16(pt.data() + 3, static_cast<std::uint16_t>(off));
        store_be16(pt.data() + 5, static_cast<std::uint16_t>(take));
        std::memcpy(pt.data() + 1 + FRAG_HDR_SIZE, data + off, take);

        Bytes wire;
        Status s = seal_frame(FLAG_ENCRYPT | FLAG_FRAGMENT, tx_cur_.key_id,
                              pt.data(), pt.size(), wire);
        if (s != Status::OK) {
            return s;
        }
        sink(wire.data(), wire.size());
        ++tx_cur_.frames_used;
        off += take;
    }
    maybe_retire_old_rx();
    return Status::OK;
}

Status SessionImpl::handle_data_payload(const RawFrame& f, const Bytes& pt,
                                        const MessageCallback& cb) {
    if (pt.empty() || pt[0] != OP_DATA) {
        return Status::BAD_FLAGS;
    }
    if (flag_fragment(f.flags)) {
        // A complete non-fragment message must not interrupt a partial one.
        Bytes assembled;
        Status s = reassembler_.insert(pt.data() + 1, pt.size() - 1,
                                       now_ms(), assembled);
        if (s == Status::OK) {
            cb(assembled.data(), assembled.size());
        }
        return s;
    }
    if (reassembler_.active()) {
        reassembler_.reset(); // new full frame supersedes stale partial
    }
    cb(pt.data() + 1, pt.size() - 1);
    return Status::OK;
}

Status SessionImpl::process_frame(const std::uint8_t* frame, std::size_t n,
                                  const FrameSink& sink,
                                  const MessageCallback& cb) {
    if (state_ == Session::State::CLOSED) {
        return Status::BAD_STATE;
    }
    RawFrame f;
    Status vs = validate_header(frame, n, config_.max_payload_length, &f);
    if (vs != Status::OK) {
        return vs;
    }
    if (flag_encrypt(f.flags) && flag_auth_only(f.flags)) {
        return Status::BAD_FLAGS;
    }

    // Plaintext bootstrap is only the initiator's CLIENT_HELLO.
    if (!flag_encrypt(f.flags) && !flag_auth_only(f.flags)) {
        if (f.payload_len >= 1 && f.payload[0] == OP_CLIENT_HELLO) {
            return handle_client_hello(f, sink);
        }
        return Status::BAD_FLAGS;
    }

    // Downgrade policy: once ENCRYPT is required, AUTH_ONLY is refused.
    if (flag_auth_only(f.flags) && !config_.allow_auth_only) {
        return Status::DOWNGRADE_DETECTED;
    }
    if (f.session_id != config_.session_id) {
        return Status::UNKNOWN_SESSION;
    }

    // Handshake control frames: only the plaintext client hello is routed by
    // its cleartext opcode; encrypted handshake frames authenticate/decrypt
    // inside their handlers before inspecting the opcode.
    if (state_ == Session::State::WAIT_SERVER_HELLO) {
        return handle_server_hello(f, frame, sink);
    }
    if (state_ == Session::State::WAIT_FINISHED) {
        return handle_finished(f, frame);
    }
    if (state_ != Session::State::ESTABLISHED) {
        return Status::BAD_STATE;
    }

    Bytes pt;
    Status os = open_frame(f, frame, pt);
    if (os != Status::OK) {
        return os;
    }
    if (f.key_id == rx_cur_.key_id) {
        ++rx_cur_.frames_used;
        maybe_retire_old_rx();
    }
    if (pt.empty()) {
        return Status::BAD_LENGTH;
    }

    if (flag_key_update(f.flags)) {
        if (pt[0] == OP_KEY_UPDATE) {
            return handle_key_update(f, pt, sink);
        }
        if (pt[0] == OP_KEY_UPDATE_ACK) {
            return handle_key_update_ack(f, pt);
        }
        return Status::BAD_FLAGS;
    }
    if (pt[0] == OP_KEY_UPDATE || pt[0] == OP_KEY_UPDATE_ACK) {
        return Status::BAD_FLAGS; // control op without its flag
    }
    return handle_data_payload(f, pt, cb);
}

void SessionImpl::close() {
    tx_cur_.wipe();
    tx_old_.wipe();
    rx_cur_.wipe();
    rx_old_.wipe();
    reassembler_.reset();
    secure_zero(nonce_c_.data(), nonce_c_.size());
    secure_zero(nonce_s_.data(), nonce_s_.size());
    secure_zero(handshake_mac_.data(), handshake_mac_.size());
    tx_seq_ = 0;
    rx_seq_high_ = 0;
    rekey_pending_ack_ = false;
    pending_new_id_ = 0;
    state_ = Session::State::CLOSED;
}

} // namespace sscp
