#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

#include "simcrypt/byte_io.hpp"
#include "simcrypt/hmac.hpp"

// DVB SimulCrypt (ETSI TS 103 197) generic message framing and the
// ECMG <-> SCS registry used by the security gateway.
//
// Wire layout (all multi-byte integers big-endian):
//   header:  protocol_version u8 = 0x03
//            message_type      u16
//            message_length    u16  (total octets of the whole message,
//                                   including the 5-byte header)
//   body:    ordered TLVs: parameter_type u16, parameter_length u16, value
//
// The gateway adds a private extension authentication TLV
// (AUTH_HMAC_SHA256_TAG) carrying a 32-byte HMAC-SHA256 over the header and
// every canonical non-authentication TLV byte.

namespace simcrypt {

constexpr std::uint8_t PROTOCOL_VERSION = 0x03;
constexpr std::uint16_t HEADER_SIZE = 5;
constexpr std::uint16_t TLV_HEADER_SIZE = 4;
constexpr std::uint16_t MAX_MESSAGE_LENGTH = 0xFFFF;

// Vendor/private extension tag for the gateway HMAC authentication TLV.
constexpr std::uint16_t AUTH_HMAC_SHA256_TAG = 0xFF01;
constexpr std::uint16_t AUTH_HMAC_SHA256_LENGTH = 32;

enum class AuthMode {
    Disabled,  // no authentication TLV is expected or verified
    Optional,  // a present authentication TLV must verify; absence is allowed
    Required   // every inbound frame must carry a valid authentication TLV
};

// ECMG <-> SCS message types (TS 103 197 registry as deployed in the wild:
// Wireshark SIMULCRYPT dissector / TSDuck ECMG-SCS profile).
enum class MessageType : std::uint16_t {
    ChannelSetup = 0x0001,
    ChannelSetupResponse = 0x0002,
    ChannelTest = 0x0003,
    ChannelTestResponse = 0x0004,
    ChannelStatus = 0x0005,
    ChannelStatusResponse = 0x0006,
    ChannelClose = 0x0007,
    ChannelCloseResponse = 0x0008,
    ChannelError = 0x0009,
    ChannelErrorResponse = 0x000A,

    StreamSetup = 0x0011,
    StreamSetupResponse = 0x0012,
    StreamStatus = 0x0013,
    StreamStatusResponse = 0x0014,
    StreamClose = 0x0015,
    StreamCloseResponse = 0x0016,
    StreamError = 0x0017,
    StreamErrorResponse = 0x0018,

    CwProvision = 0x0021,
    EcmResponse = 0x0022,
};

const char* messageTypeName(std::uint16_t type) noexcept;

// ECMG <-> SCS parameter types (TS 103 197 Table registry; the tags that
// anchor the security invariants are confirmed by real CW_provision captures
// and the TSDuck/Wireshark registries).
enum class ParameterType : std::uint16_t {
    SuperCasId = 0x0001,

    MinCpDuration = 0x0009,    // u16
    LeadCw = 0x000A,           // u8
    CwPerMsg = 0x000B,         // u8: number of CW carriers in CW_provision
    MaxCompTime = 0x000C,      // u16
    AccessCriteria = 0x000D,   // opaque variable
    EcmChannelId = 0x000E,     // u16
    EcmStreamId = 0x000F,      // u16
    EcmChannelStatus = 0x0010, // u16
    EcmStreamStatus = 0x0011,  // u16
    CpNumber = 0x0012,         // u16 crypto-period counter
    CpDuration = 0x0013,       // u16
    CpCwCombination = 0x0014,  // value = u16 CP_number + CW bytes
    EcmDatagram = 0x0015,      // opaque encrypted ECM
    AcDelayStart = 0x0016,     // signed u16
    AcDelayStop = 0x0017,      // signed u16
    AccessCriteriaTransferMode = 0x0018,  // u8 boolean

    AuthHmacSha256 = AUTH_HMAC_SHA256_TAG  // private extension
};

// SimulCrypt status codes carried by *_status / *_setup_response TLVs.
enum class SimulCryptStatus : std::uint16_t {
    Ok = 0x0000,
    Error = 0x0001
};

enum class FrameError {
    None = 0,
    TruncatedHeader,
    BadVersion,
    BadLengthField,
    FrameLengthMismatch,
    TlvTruncated,
    TlvLengthOverflow,
    TlvAccumulationMismatch
};

const char* frameErrorName(FrameError error) noexcept;

struct ParsedTlv {
    std::uint16_t type = 0;
    std::uint16_t length = 0;
    std::size_t offset = 0;  // byte offset of the TLV header in the frame
};

struct ParsedMessage {
    std::uint8_t version = 0;
    std::uint16_t type = 0;
    std::uint16_t message_length = 0;
    const std::uint8_t* data = nullptr;
    std::size_t size = 0;
    std::vector<ParsedTlv> tlvs;

    const std::uint8_t* value(const ParsedTlv& tlv) const noexcept {
        return data + tlv.offset + TLV_HEADER_SIZE;
    }

    std::size_t tlvTotalSize(const ParsedTlv& tlv) const noexcept {
        return static_cast<std::size_t>(TLV_HEADER_SIZE) + tlv.length;
    }

    const ParsedTlv* findFirst(std::uint16_t tag) const;
    std::vector<const ParsedTlv*> findAll(std::uint16_t tag) const;
};

// Strict canonical parse: verifies version, the header length field against
// the buffer size, and that the body is exactly a concatenation of well
// formed TLVs (no overruns, no trailing redundancy).
bool parseFrame(const Bytes& frame, ParsedMessage& out, FrameError& error);

enum class AuthStatus {
    Ok,
    Missing,
    Multiple,
    BadLength,
    Mismatch
};

const char* authStatusName(AuthStatus status) noexcept;

// Verifies the extension HMAC-SHA256 TLV. The authenticated bytes are the
// 5-byte header followed by the raw bytes of every TLV except the auth TLV
// itself (in wire order). Comparison is constant time.
AuthStatus verifyAuthentication(const ParsedMessage& message,
                                 const Bytes& hmac_key);

// Transport framing helper for the session layer's receive loop.
enum class FrameProbe {
    NeedMoreHeader,  // fewer than 5 bytes available
    InvalidHeader,   // bad version or length < header size
    Complete         // *total_length holds the declared frame length
};
FrameProbe probeFrameLength(const std::uint8_t* data, std::size_t available,
                             std::size_t& total_length) noexcept;

// Canonical TLV/message builder. TLV insertion order is preserved and every
// emitted length is big-endian.
class FrameBuilder {
public:
    explicit FrameBuilder(std::uint16_t message_type) : type_(message_type) {}

    FrameBuilder& addRaw(std::uint16_t parameter_type,
                         const std::uint8_t* value, std::size_t length) {
        appendBeU16(body_, parameter_type);
        appendBeU16(body_, static_cast<std::uint16_t>(length));
        if (length > 0 && value != nullptr) {
            body_.insert(body_.end(), value, value + length);
        }
        return *this;
    }

    FrameBuilder& addBytes(std::uint16_t parameter_type, const Bytes& value) {
        return addRaw(parameter_type, value.empty() ? nullptr : value.data(),
                      value.size());
    }

    FrameBuilder& addU8(std::uint16_t parameter_type, std::uint8_t value) {
        return addRaw(parameter_type, &value, 1);
    }

    FrameBuilder& addU16(std::uint16_t parameter_type, std::uint16_t value) {
        std::uint8_t encoded[2];
        writeBeU16(encoded, value);
        return addRaw(parameter_type, encoded, sizeof(encoded));
    }

    FrameBuilder& addU32(std::uint16_t parameter_type, std::uint32_t value) {
        std::uint8_t encoded[4];
        writeBeU32(encoded, value);
        return addRaw(parameter_type, encoded, sizeof(encoded));
    }

    const Bytes& body() const noexcept { return body_; }

    // Header + TLV body with message_length = total frame size.
    Bytes buildUnsigned() const;

    // Header (with the final total length) + body + one AUTH TLV carrying
    // HMAC-SHA256 over header and body.
    Bytes buildSigned(const Bytes& hmac_key,
                      std::uint16_t auth_tag = AUTH_HMAC_SHA256_TAG) const;

private:
    std::uint16_t type_;
    Bytes body_;
};

// A single CP_CW_combination entry: crypto-period number and its CW bytes.
struct CwCombination {
    std::uint16_t cp = 0;
    Bytes cw;
};

// Convenience factories for the messages required by the gateway contract.
Bytes buildChannelSetupFrame(std::uint16_t channel_id,
                            std::uint16_t super_cas_id,
                            const Bytes& hmac_key, bool authenticated);
Bytes buildChannelTestFrame(std::uint16_t channel_id, const Bytes& hmac_key,
                            bool authenticated);
Bytes buildChannelStatusFrame(std::uint16_t channel_id,
                              std::uint16_t channel_status,
                              const Bytes& hmac_key, bool authenticated);
Bytes buildChannelCloseFrame(std::uint16_t channel_id, const Bytes& hmac_key,
                             bool authenticated);

Bytes buildStreamSetupFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            std::uint8_t cw_per_msg, const Bytes& hmac_key,
                            bool authenticated);
Bytes buildStreamStatusFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                             std::uint16_t stream_status,
                             const Bytes& hmac_key, bool authenticated);
Bytes buildStreamCloseFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            const Bytes& hmac_key, bool authenticated);

Bytes buildCwProvisionFrame(
    std::uint16_t channel_id, std::uint16_t stream_id, std::uint16_t cp_number,
    const Bytes& access_criteria, std::uint8_t cw_per_msg,
    const std::vector<CwCombination>& combinations, const Bytes& hmac_key,
    bool authenticated);

Bytes buildEcmResponseFrame(std::uint16_t channel_id, std::uint16_t stream_id,
                            const Bytes& ecm_datagram, const Bytes& hmac_key,
                            bool authenticated);

}  // namespace simcrypt
