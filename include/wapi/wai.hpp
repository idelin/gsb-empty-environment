#pragma once

#include <array>
#include <cstdint>
#include <unordered_map>
#include <vector>
#include "wapi/types.hpp"

namespace wapi {

// EtherType used for WAI control-plane frames.
inline constexpr uint16_t kWaiEtherType = 0x88B4;

// Supported WAI protocol version.
inline constexpr uint16_t kWaiVersion = 1;

// Fixed on-wire WAI header size (10 bytes), all multi-byte fields big-endian:
//   version(2) type(1) subtype(1) reserved(1) flags(1)
//   packet sequence(2) fragment sequence(2)
inline constexpr std::size_t kWaiHeaderSize = 10;

// flags byte bit definitions.
inline constexpr uint8_t kWaiFlagMoreFragments = 0x01;

struct WaiHeader {
    uint16_t version = kWaiVersion;
    WaiType type = WaiType::kUnicast;
    WaiSubtype subtype = WaiSubtype::kAuthActivation;
    uint8_t reserved = 0;
    bool moreFragments = false;
    uint16_t packetSequence = 0;
    uint16_t fragmentSequence = 0;
};

// Reassembled WAI message delivered to the upper layer. The payload is the
// concatenated fragment payload in strict fragment-sequence order.
struct WaiMessage {
    WaiHeader header{};
    Bytes payload;
};

// Fixed security binding carried inside every WAI fragment payload:
//   challenge random number (16) || key identifier (16).
// All fragments of one packet sequence must present identical binding material.
inline constexpr std::size_t kChallengeSize = 16;
inline constexpr std::size_t kKeyIdSize = 16;
inline constexpr std::size_t kWaiBindingSize = kChallengeSize + kKeyIdSize;

struct WaiBinding {
    std::array<uint8_t, kChallengeSize> challenge{};
    std::array<uint8_t, kKeyIdSize> keyId{};
};

Status parseWaiHeader(const uint8_t* frame, std::size_t len, WaiHeader& out) noexcept;
Status encodeWaiHeader(const WaiHeader& hdr, uint8_t out[kWaiHeaderSize]) noexcept;

// Extract and validate the challenge/key-id binding from a fragment payload.
Status parseWaiBinding(const uint8_t* payload,
                       std::size_t len,
                       WaiBinding& out) noexcept;

// Control-plane reassembler and state machine. One instance owns all in-flight
// reassembly contexts and the protocol state, making it directly embeddable.
class WaiReassembler {
public:
    // Limits protect against memory-exhaustion and fragment-count abuse.
    WaiReassembler(std::size_t maxTotalPayload = 8192,
                   std::size_t maxFragments = 64) noexcept;

    // Feed one received WAI frame (header + fragment payload). On completion of
    // a packet sequence the reassembled message is written to out and kOk is
    // returned. Non-terminal valid fragments return kOk with out untouched;
    // every attack / malformed input returns a specific failure status.
    Status ingest(const uint8_t* frame, std::size_t len, WaiMessage& out);

    // Drop all partial reassembly state (e.g. on session teardown).
    void clear();

    std::size_t pendingCount() const noexcept { return contexts_.size(); }

private:
    struct Context {
        WaiHeader firstHeader{};
        WaiBinding binding{};
        std::size_t receivedFragments = 0;
        std::size_t totalBytes = 0;
        std::vector<Bytes> fragments;
        bool sawFinal = false;
    };

    std::size_t maxTotalPayload_;
    std::size_t maxFragments_;
    std::unordered_map<uint16_t, Context> contexts_;

    // Highest completed packet sequence, used to reject replay / downgrade.
    bool haveLastCompleted_ = false;
    uint16_t lastCompleted_ = 0;

    // Protocol state machine over message subtypes.
    enum class Phase {
        kIdle,
        kActivated,
        kAccessAuthRequested,
        kAccessAuthenticated,
        kUnicastEstablished,
        kMulticastAnnounced,
    };
    Phase phase_ = Phase::kIdle;

    Status checkStateTransition(WaiType type, WaiSubtype subtype);
};

}  // namespace wapi
