#ifndef SSHV_ERROR_HPP
#define SSHV_ERROR_HPP

#include <cstddef>
#include <cstdint>

namespace sshv {

// Direction of a TCP byte stream as seen by the verification point.
enum class Direction : std::uint8_t {
    Client = 0,
    Server = 1,
};

// Result/error codes produced by the verification library.
// `Ok` means the stream is healthy so far (more bytes may be needed).
enum class Error : int {
    Ok = 0,
    InvalidArgument,

    // Version identification exchange (RFC 4253 section 4.2).
    VersionLineTooLong,
    VersionMalformed,
    VersionDowngrade,
    TooManyPreludeLines,
    PreludeBufferTooLarge,

    // Binary packet framing (RFC 4253 section 6).
    PacketHeaderTruncated,
    PacketLengthTooLarge,
    PacketLengthInvalid,
    PaddingLengthTooShort,
    PaddingLengthInvalid,
    PaddingAlignment,
    PacketTruncated,

    // KEXINIT parsing / policy.
    KexInitTruncated,
    KexInitMalformed,
    WeakAlgorithmDetected,

    // Strict KEX / Terrapin (CVE-2023-48795) state machine.
    FirstPacketNotKexInit,
    ForbiddenMessageBeforeNewKeys,
    UnexpectedMessageOrder,
    SequenceDiscontinuity,
    SequenceNotReset,
    StrictKexNotNegotiated,

    // RFC 8308 extension information liveness check.
    ExtInfoStripped,
    ExtInfoMissing,

    StreamEnded,
};

const char* errorToString(Error error) noexcept;

// SSH message type numbers relevant to the handshake window.
enum SshMessageType : std::uint8_t {
    SSH_MSG_DISCONNECT = 1,
    SSH_MSG_IGNORE = 2,
    SSH_MSG_UNIMPLEMENTED = 3,
    SSH_MSG_DEBUG = 4,
    SSH_MSG_SERVICE_REQUEST = 5,
    SSH_MSG_SERVICE_ACCEPT = 6,
    SSH_MSG_EXT_INFO = 7,
    SSH_MSG_KEXINIT = 20,
    SSH_MSG_NEWKEYS = 21,
    SSH_MSG_KEXDH_INIT = 30,          // also SSH_MSG_KEX_ECDH_INIT
    SSH_MSG_KEXDH_REPLY = 31,          // also SSH_MSG_KEX_ECDH_REPLY
    SSH_MSG_KEX_DHGEX_REQUEST = 32,
    SSH_MSG_KEX_DHGEX_GROUP = 33,
    SSH_MSG_KEX_DHGEX_INIT = 34,
    SSH_MSG_KEX_DHGEX_REPLY = 35,
};

// Strict KEX pseudo-algorithm markers (OpenSSH Terrapin mitigation).
constexpr const char* kStrictClientMarker = "kex-strict-c-v00@openssh.com";
constexpr const char* kStrictServerMarker = "kex-strict-s-v00@openssh.com";

// RFC 8308 extension-info indicators, advertised inside kex_algorithms.
constexpr const char* kExtInfoClientIndicator = "ext-info-c";
constexpr const char* kExtInfoServerIndicator = "ext-info-s";

// Protocol / hardening limits.
constexpr std::size_t kMaxVersionLineLength = 255;
constexpr std::size_t kDefaultMaxPreludeLines = 16;
constexpr std::size_t kDefaultMaxPreludeBytes = 4096;
constexpr std::uint32_t kDefaultMaxPacketLength = 262144u;
constexpr std::size_t kDefaultBlockSize = 8;  // "none" cipher pre-NEWKEYS
constexpr std::uint8_t kMinPaddingLength = 4;

}  // namespace sshv

#endif  // SSHV_ERROR_HPP
