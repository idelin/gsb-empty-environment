#pragma once

#include "ptp_security/key_store.hpp"
#include "ptp_security/status.hpp"
#include "ptp_security/ptp_builder.hpp"
#include "ptp_security/sequence_window.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ptpsec {

struct VerifyResult {
    Status status = Status::MalformedPacket;
    bool authenticated = false;
    bool pending = false;
    std::string reason;

    std::uint8_t domain_number = 0;
    PortIdentity source_port_identity;
    std::uint8_t message_type = 0;
    std::uint16_t sequence_id = 0;
    std::uint8_t spp = 0;
    std::uint32_t key_id = 0;
    ByteVector icv;
    ByteVector disclosed_key;
    std::uint64_t ticket = 0;
};

struct SealOptions {
    std::uint8_t spp = 0;
    std::uint32_t key_id = 0;
    ByteVector disclosed_key;
    ByteVector gmac_iv; // Empty => deterministic context-derived 12-byte IV.
};

struct SealOutcome {
    bool ok = false;
    Status status = Status::InvalidArgument;
    std::string error;
    ByteVector packet;
};

struct VerifyOptions {
    // For AES-128-GMAC. Empty selects the deterministic context-derived IV
    // used by the library's default Prong A security profile.
    ByteVector gmac_iv;
};

struct DelayedDisclosure {
    std::uint8_t domain_number = 0;
    std::uint8_t spp = 0;
    std::uint32_t key_id = 0;   // Matches the pending Auth TLV KeyID/interval.
    std::uint32_t key_index = 0; // Position in the one-way hash chain.
    ByteVector key;
    std::uint64_t slot = 0;
};

struct ChainTrust {
    ByteVector anchor;
    std::uint32_t anchor_index = 0;
    std::uint32_t maximum_depth = 1024;
    std::uint32_t disclosure_delay_intervals = 1;
};

struct DisclosureOutcome {
    bool ok = false;
    Status status = Status::Ok;
    std::string error;
    std::vector<std::uint64_t> released_tickets;
    std::vector<VerifyResult> results;
};

struct PendingInfo {
    std::uint64_t ticket = 0;
    ReplayKey replay_key;
    std::uint16_t sequence_id = 0;
    std::uint32_t key_id = 0;
    std::uint64_t received_slot = 0;
    ByteVector packet_digest_snapshot;
};

class PtpSecurityEngine {
public:
    explicit PtpSecurityEngine(std::size_t window_capacity = 128);

    KeyStore& keyStore();
    const KeyStore& keyStore() const;
    ReplayWindowRegistry& replayWindows();

    void setChainTrust(std::uint8_t domain_number, std::uint8_t spp, ChainTrust trust);

    SealOutcome sealPacket(const PtpPacketBuilder& builder, const SealOptions& options) const;

    // Immediate Security Processing: parse, locate Auth TLV, verify ICV and
    // commit the modulo wrap replay window only after cryptographic success.
    VerifyResult verifyImmediate(const ByteVector& packet,
                                 const VerifyOptions& options = {}) const;

    // Delayed Security Processing phase one: validate framing/policy and cache
    // a digest snapshot plus the signed prefix until the chain key is disclosed.
    VerifyResult submitDelayed(const ByteVector& packet, std::uint64_t current_slot);

    // Delayed Security Processing phase two: validate disclosure timing and
    // hash-chain linkage to the trust anchor, then release verification results.
    DisclosureOutcome processDisclosure(const DelayedDisclosure& disclosure);

    std::optional<VerifyResult> takeReleasedResult(std::uint64_t ticket);
    std::optional<PendingInfo> pendingInfo(std::uint64_t ticket) const;
    std::vector<std::uint64_t> pendingTickets() const;
    std::size_t pendingCount() const;

    void clearReplayState();

    static ByteVector deriveGmacIv(std::uint8_t domain_number, std::uint8_t spp,
                                  std::uint8_t message_type,
                                  const PortIdentity& source,
                                  std::uint16_t sequence_id, std::uint32_t key_id);

private:
    struct PendingEntry {
        std::uint64_t ticket = 0;
        std::uint64_t received_slot = 0;
        ReplayKey replay_key;
        std::uint16_t sequence_id = 0;
        std::uint32_t key_id = 0;
        MacAlgorithm algorithm = MacAlgorithm::HmacSha256_128;
        std::size_t icv_length = 16;
        ByteVector covered_prefix;
        ByteVector icv;
        ByteVector gmac_iv;
        ByteVector digest_snapshot;
        VerifyResult metadata;
    };

    struct PendingLookup {
        ReplayKey key;
        std::uint16_t sequence_id = 0;

        bool operator<(const PendingLookup& other) const;
    };

    VerifyResult verifyPacket(const ByteVector& packet, bool delayed,
                             std::uint64_t current_slot) const;

    KeyStore key_store_;
    ReplayWindowRegistry replay_windows_;
    std::map<std::pair<std::uint8_t, std::uint8_t>, ChainTrust> chain_trust_;
    std::map<std::uint64_t, PendingEntry> pending_;
    std::map<PendingLookup, std::uint64_t> pending_index_;
    std::map<std::uint64_t, VerifyResult> released_;
    std::uint64_t next_ticket_ = 1;
};

// Builds a bounded one-way SHA-256 key chain. Result index 0 is the published
// trust anchor C0; chain[index] = H(chain[index + 1]) in generation direction.
ByteVector generateSha256KeyChainEntry(const ByteVector& terminal_seed,
                                        std::uint32_t index_from_terminal,
                                        std::uint32_t depth);
std::vector<ByteVector> generateSha256KeyChain(std::uint32_t depth,
                                               const ByteVector& terminal_seed);

} // namespace ptpsec
