#pragma once

#include "wg/crypto.hpp"
#include "wg/messages.hpp"

namespace wg {

struct StaticKeyPair {
    Key private_key{};
    Key public_key{};
};

// Pure WireGuard Noise_IKpsk2 transcript engine. It performs the prescribed
// MixHash/MixKey/DH sequence but intentionally leaves MAC1, MAC2, TAI64N
// policy, and session indexing to the higher-level handshake classes.
class NoiseHandshake {
public:
    NoiseHandshake(const CryptoSuite& crypto, const StaticKeyPair& local,
                   const Key& peer_static_public, const Key& preshared_key);
    ~NoiseHandshake();

    NoiseHandshake(const NoiseHandshake&) = delete;
    NoiseHandshake& operator=(const NoiseHandshake&) = delete;

    std::vector<std::uint8_t> create_initiation(
        std::uint32_t sender_index, const Tai64n& timestamp,
        // A non-null value is the 16-byte Cookie used as the MAC2 key.
        const Mac* cookie = nullptr);
    bool consume_initiation(ByteSpan packet, Key& learned_static,
                            Tai64n& timestamp);
    std::vector<std::uint8_t> create_response(std::uint32_t sender_index,
                                              const Mac* cookie = nullptr);
    bool consume_response(ByteSpan packet);

    bool take_transport_keys(bool initiator, Key& send_key, Key& recv_key);
    void clear_material() noexcept;

private:
    enum class State {
        Initial,
        InitiationCreated,
        InitiationConsumed,
        ResponseCreated,
        ResponseConsumed,
        Failed
    };

    struct Snapshot {
        Hash chaining_key{};
        Hash hash{};
        Key temp_key{};
        Key remote_ephemeral{};
        Key remote_static{};
        std::uint32_t remote_index = 0;
        State state = State::Initial;
    };

    void initialize();
    Snapshot snapshot() const;
    void restore(const Snapshot& saved);
    void mix_hash(const std::uint8_t* data, std::size_t size);
    void mix_key(const std::uint8_t* data, std::size_t size);
    bool mix_dh(const Key& private_key, const Key& public_key);
    Key kdf1(const Key& chaining_key, const std::uint8_t* data,
             std::size_t size) const;
    void kdf2(const Key& chaining_key, const std::uint8_t* data,
              std::size_t size, Key& out1, Key& out2) const;
    Key hmac(const Key& key, const std::uint8_t* data,
             std::size_t size) const;
    void patch_mac1(std::vector<std::uint8_t>& packet,
                    std::size_t mac1_offset) const;
    void patch_mac2(std::vector<std::uint8_t>& packet,
                    std::size_t mac2_offset, const Mac* cookie) const;

    CryptoSuite crypto_;
    StaticKeyPair local_{};
    Key peer_static_{};
    Key preshared_key_{};
    Key ephemeral_private_{};
    Key ephemeral_public_{};
    Key remote_ephemeral_{};
    Key remote_static_{};
    Hash chaining_key_{};
    Hash hash_{};
    Key temp_key_{};
    std::uint32_t local_index_ = 0;
    std::uint32_t remote_index_ = 0;
    State state_ = State::Initial;
};

}  // namespace wg
