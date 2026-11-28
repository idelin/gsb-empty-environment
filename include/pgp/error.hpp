#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>

namespace pgp {

enum class ErrorCode : std::uint16_t {
    Ok = 0,

    Truncated,
    InvalidPacketHeader,
    InvalidPacketTag,
    InvalidPacketLength,
    LengthOverflow,
    BodyTooLarge,
    TooManyPackets,
    TooManyPartialSegments,
    PartialBodyNotAllowed,
    MalformedPacketBody,

    EFAIL_UNAUTHENTICATED_SED,
    EFAIL_MULTIPLE_LITERAL_PACKETS,
    EFAIL_PLAINTEXT_ENCRYPTED_MIX,
    SEIPD_INVALID_VERSION,
    SEIPD_V1_MDC_REQUIRED,
    SEIPD_V2_INVALID_CIPHER,
    SEIPD_V2_INVALID_AEAD,
    SEIPD_V2_INVALID_CHUNK_SIZE,
    SEIPD_MALFORMED,
    WEAK_CIPHER_ALGORITHM,
    WEAK_HASH_ALGORITHM,

    UnsupportedCompressionAlgorithm,
    CompressedDataLimitExceeded,
    CompressedDataCorrupt,
    CompressionRecursionLimit,

    InvalidPublicKeyPacket,
    UnsupportedKeyVersion,
    UnsupportedKeyAlgorithm,
    FingerprintLengthOverflow,
    InvalidSignaturePacket,
    InvalidSignatureSubpacket,
    UnhashedCriticalSubpacket,
    MissingPrimaryKeyBindingSignature,
    InvalidPrimaryKeyBindingSignature,
    InvalidSubkeyBindingSignature,
    OrphanSubkey,
    SignatureWithoutKey,
};

[[nodiscard]] const char* to_string(ErrorCode code) noexcept;

struct Error {
    ErrorCode code = ErrorCode::Ok;
    std::size_t offset = 0;
    std::string message;

    [[nodiscard]] bool ok() const noexcept { return code == ErrorCode::Ok; }
    explicit operator bool() const noexcept { return !ok(); }
};

[[nodiscard]] inline Error make_error(ErrorCode code, std::size_t offset,
                                      std::string message = {}) {
    return Error{code, offset, std::move(message)};
}

}  // namespace pgp
