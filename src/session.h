#pragma once

#include <array>
#include <cstdint>

#include "frame.h"
#include "reassembly.h"
#include "sscp/sscp.h"
#include "sscp_internal.h"

namespace sscp {

struct KeySlot {
    std::array<std::uint8_t, KEY_SIZE> key{};
    std::uint16_t key_id = 0;
    bool valid = false;
    std::uint32_t frames_used = 0; // successful frames under the *new* key

    void wipe() {
        secure_zero(key.data(), key.size());
        key_id = 0;
        valid = false;
        frames_used = 0;
    }
};

class SessionImpl {
public:
    SessionImpl(const SessionConfig& cfg, IRng* rng, IClock* clock,
                bool owns_rng, bool owns_clock);
    ~SessionImpl();

    Status start_handshake(const FrameSink& sink);
    Status process_frame(const std::uint8_t* frame, std::size_t n,
                         const FrameSink& sink, const MessageCallback& cb);
    Status send(const std::uint8_t* data, std::size_t n,
                const FrameSink& sink);
    Status rotate_keys(const FrameSink& sink);
    void close();

    Session::State state() const {
        return state_;
    }
    std::uint16_t session_id() const {
        return config_.session_id;
    }
    std::uint16_t tx_key_id() const {
        return tx_cur_.key_id;
    }
    std::uint32_t tx_sequence() const {
        return tx_seq_;
    }
    std::uint32_t rx_sequence() const {
        return rx_seq_high_;
    }
    void set_rx_sequence_for_test(std::uint32_t v) {
        rx_seq_high_ = v;
    }

private:
    // Frame construction / protection.
    Status seal_frame(std::uint8_t flags, std::uint16_t key_id,
                      const std::uint8_t* pt, std::size_t pt_len,
                      Bytes& wire);
    Status open_frame(const RawFrame& f, const std::uint8_t* frame,
                      Bytes& pt);
    void build_iv_for_slot(std::uint16_t key_id, std::uint8_t direction,
                           std::uint32_t seq, std::uint8_t iv[12]) const;

    // Handshake steps.
    Status send_client_hello(const FrameSink& sink);
    Status handle_client_hello(const RawFrame& f, const FrameSink& sink);
    Status handle_server_hello(const RawFrame& f, const std::uint8_t* frame,
                               const FrameSink& sink);
    Status handle_finished(const RawFrame& f, const std::uint8_t* frame);
    void derive_session_keys();
    Bytes finished_mac() const;

    // Rekey path.
    Status handle_key_update(const RawFrame& f, const Bytes& pt,
                             const FrameSink& sink);
    Status handle_key_update_ack(const RawFrame& f, const Bytes& pt);
    void install_new_tx_key(std::uint16_t new_id,
                            const std::uint8_t nonce[CHALLENGE_SIZE]);
    void install_new_rx_key(std::uint16_t new_id,
                            const std::uint8_t nonce[CHALLENGE_SIZE]);
    void maybe_retire_old_rx();

    // Data / fragmentation.
    Status handle_data_payload(const RawFrame& f, const Bytes& pt,
                               const MessageCallback& cb);

    bool rng_bytes(std::uint8_t* out, std::size_t n);
    std::uint64_t now_ms() const;
    std::uint8_t self_direction() const {
        return config_.initiator ? 0x01 : 0x02;
    }
    std::uint8_t peer_direction() const {
        return config_.initiator ? 0x02 : 0x01;
    }

    SessionConfig config_;
    IRng* rng_;
    IClock* clock_;
    bool owns_rng_;
    bool owns_clock_;
    Session::State state_ = Session::State::IDLE;

    // Handshake challenges / transcript.
    std::array<std::uint8_t, CHALLENGE_SIZE> nonce_c_{};
    std::array<std::uint8_t, CHALLENGE_SIZE> nonce_s_{};
    std::array<std::uint8_t, HMAC_SIZE> handshake_mac_{};

    // Key slots: current and previous (rekey window).
    KeySlot tx_cur_, tx_old_;
    KeySlot rx_cur_, rx_old_;
    bool rekey_pending_ack_ = false;
    std::uint16_t pending_new_id_ = 0;

    // Per-direction monotonic counters (never wrap, never reach SEQ_MAX).
    std::uint32_t tx_seq_ = 0;
    std::uint32_t rx_seq_high_ = 0; // highest accepted seq

    Reassembler reassembler_;
};

} // namespace sscp
