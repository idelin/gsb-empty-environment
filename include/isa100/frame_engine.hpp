#pragma once

#include "isa100/ccm_star.hpp"
#include "isa100/keys.hpp"
#include "isa100/nonce.hpp"
#include "isa100/replay_window.hpp"
#include "isa100/security_header.hpp"
#include "isa100/types.hpp"

#include <cstdint>
#include <map>

namespace isa100 {

// Deployable security policy. Values encode the gateway operator's contract
// with the peer network; tightening them is the primary defense against MIC
// length downgrade and weak-level control frames.
struct SecurityPolicy {
    std::uint32_t default_min_mic_bits = 32;
    std::uint32_t control_min_mic_bits = 128; // valve commands require MIC-128
    bool control_require_encryption = true;    // control frames must be Enc+MIC
    std::size_t replay_window_width = 64;      // ASN bitmap window per peer
    std::size_t nonce_cache_capacity = 512;    // exact-nonce LRU per peer
    std::size_t max_frame_bytes = 4096;        // hard frame length ceiling
    bool enforce_peer_short_binding = true;     // bind short address to contract
};

// Per-peer contract: identity binding (EUI-64 <-> short address <-> subnet),
// minimum accepted MIC strength and the ASN replay window / nonce cache.
class PeerContract {
public:
    PeerContract();
    PeerContract(std::uint64_t eui64, std::uint16_t short_address,
                  std::uint16_t subnet_id, std::size_t window_width = 64,
                  std::size_t nonce_capacity = 512);

    std::uint64_t eui64 = 0;
    std::uint16_t short_addr = 0;
    std::uint16_t subnet_id = 0;
    std::uint8_t bound_key_index = 0; // used when Key ID Mode == Implicit
    std::uint32_t min_mic_bits = 32;
    ReplayWindow dl_window; // ASN sliding window for data-link frames
    ReplayWindow tl_window; // 32-bit counter window for transport frames
    NonceCache nonces;      // shared exact-nonce cache across both layers
};

class PeerRegistry {
public:
    // Insert or replace the contract keyed by its EUI-64.
    PeerContract& upsert(PeerContract contract);
    PeerContract* find(std::uint64_t eui64);
    const PeerContract* find(std::uint64_t eui64) const;
    bool erase(std::uint64_t eui64);
    std::size_t size() const;

private:
    std::map<std::uint64_t, PeerContract> peers_;
};

struct SealWireRequest {
    Layer layer = Layer::DataLink;
    FrameClass frame_class = FrameClass::SessionData;
    NonceContext identity;
    SecurityLevel level = SecurityLevel::EncMic128;
    KeyCredential key; // role is checked against frame_class policy
    ByteSpan payload;
    KeyIdMode key_mode = KeyIdMode::KeyIndex;
};

struct SealWireResult {
    Bytes frame;
    std::array<Byte, kNonceBytes> nonce{};
};

struct OpenWireResult {
    Bytes payload;
    Layer layer = Layer::DataLink;
    FrameClass frame_class = FrameClass::GenericData;
    NonceContext identity;
    AuxSecurityHeader security_header;
    std::array<Byte, kNonceBytes> nonce{};
    // Points into the engine KeyStore; valid until the store is mutated.
    const KeyCredential* key = nullptr;
};

// Embeddable ISA100.11a security frame engine. All state is instance-scoped
// and thread-confined to the gateway's frame processing task; no globals.
class FrameEngine {
public:
    explicit FrameEngine(SecurityPolicy policy = SecurityPolicy{});

    KeyStore& key_store() noexcept { return key_store_; }
    const KeyStore& key_store() const noexcept { return key_store_; }
    PeerRegistry& peer_registry() noexcept { return peers_; }
    const PeerRegistry& peer_registry() const noexcept { return peers_; }
    const SecurityPolicy& policy() const noexcept { return policy_; }

    // Build a complete canonical secured frame. Enforces key-role policy and
    // MIC-strength policy before any cryptographic operation.
    Result<SealWireResult> seal_wire(const SealWireRequest& request);

    // Parse, authenticate and replay-check a complete canonical frame.
    Result<OpenWireResult> open_wire(ByteSpan frame);

private:
    SecurityPolicy policy_;
    KeyStore key_store_;
    PeerRegistry peers_;
};

} // namespace isa100
