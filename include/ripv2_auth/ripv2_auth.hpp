#pragma once

#include "ripv2_auth/key_ring.hpp"
#include "ripv2_auth/peer_state.hpp"
#include "ripv2_auth/sha256.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace ripauth {

constexpr uint8_t kRipCommandResponse = 2;
constexpr uint8_t kRipVersion2 = 2;
constexpr uint16_t kRipAuthenticationFamily = 0xFFFFU;
constexpr uint16_t kRipAuthTypeSimplePassword = 0x0002U;
constexpr uint16_t kRipAuthTypeCryptographic = 0x0003U;
constexpr uint16_t kRipAuthSummaryRouteTag = 0x0001U;

constexpr size_t kRipHeaderSize = 4;
constexpr size_t kRipRouteEntrySize = 20;
constexpr size_t kRipAuthDescriptorSize = 20;
constexpr size_t kRipAuthTrailerMarkerSize = 4;
constexpr size_t kRipHmacSha256Length = kSha256DigestSize;

enum class FrameStatus {
    Ok,
    FrameTooShort,
    UnsupportedRipVersion,
    InvalidRipHeaderZero,
    MissingAuthenticationDescriptor,
    CleartextPasswordRejected,
    UnsupportedAuthenticationType,
    InvalidPacketLength,
    InvalidAuthDataLength,
    ReservedAuthenticationBitsSet,
    InvalidAuthTrailerMarker,
    FrameLengthMismatch,
    UnexpectedTrailingBytes,
    UnexpectedAuthenticationFamily,
    UnknownKeyId,
    KeyWindowClosed,
    SignatureMismatch,
    SequenceDuplicate,
    SequenceRollback,
    InvalidArgument
};

const char* frame_status_name(FrameStatus status);

struct RouteEntry {
    uint16_t address_family = 2;
    uint16_t route_tag = 0;
    uint32_t address = 0;
    uint32_t subnet_mask = 0;
    uint32_t next_hop = 0;
    uint32_t metric = 0;

    static RouteEntry decode(const uint8_t* bytes);
    void encode(uint8_t* output) const;
};

struct AuthenticationDescriptor {
    uint16_t rip_packet_length = 0;
    uint8_t key_id = 0;
    uint8_t auth_data_length = 0;
    uint32_t sequence_number = 0;
    std::array<uint8_t, 8> reserved{};
};

struct ParsedRipFrame {
    uint8_t command = kRipCommandResponse;
    uint8_t version = kRipVersion2;
    uint16_t header_reserved = 0;
    AuthenticationDescriptor authentication{};
    std::vector<RouteEntry> routes;

    size_t regular_packet_length = 0;
    size_t trailer_marker_offset = 0;
    size_t digest_offset = 0;
    Sha256Digest digest{};
};

struct ParseResult {
    FrameStatus status = FrameStatus::FrameTooShort;
    std::string message;
    ParsedRipFrame frame;

    bool ok() const { return status == FrameStatus::Ok; }
};

ParseResult parse_ripv2_authenticated_frame(const std::vector<uint8_t>& wire);

std::vector<uint8_t> build_authenticated_frame(const KeyRecord& key,
                                               uint32_t sequence_number,
                                               const std::vector<RouteEntry>& routes,
                                               uint8_t command = kRipCommandResponse);

struct VerificationOptions {
    int64_t now_seconds = 0;
    ReplayPolicy replay_policy{};
    bool enforce_key_window = true;
    bool enforce_replay = true;
};

struct VerificationResult {
    FrameStatus status = FrameStatus::FrameTooShort;
    std::string message;
    ParsedRipFrame frame;
    const KeyRecord* key = nullptr;
    ReplayDecision replay_decision = ReplayDecision::Accepted;

    bool ok() const { return status == FrameStatus::Ok; }
};

class RipAuthService {
public:
    RipAuthService() = default;
    explicit RipAuthService(KeyRing key_ring) : key_ring_(std::move(key_ring)) {}

    KeyRing& key_ring() { return key_ring_; }
    const KeyRing& key_ring() const { return key_ring_; }
    ReplayStateMachine& replay_state() { return replay_state_; }
    const ReplayStateMachine& replay_state() const { return replay_state_; }

    VerificationResult verify_frame(const std::string& interface_name,
                                    const Ipv4Address& source_address,
                                    const std::vector<uint8_t>& wire,
                                    const VerificationOptions& options) ;

    std::vector<uint8_t> sign_frame(const std::string& interface_name,
                                    uint8_t key_id,
                                    uint32_t sequence_number,
                                    const std::vector<RouteEntry>& routes) const;

private:
    KeyRing key_ring_;
    ReplayStateMachine replay_state_;
};

}  // namespace ripauth
