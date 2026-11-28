#include "pgp/error.hpp"

namespace pgp {

const char* to_string(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::Ok:
            return "OK";
        case ErrorCode::Truncated:
            return "TRUNCATED";
        case ErrorCode::InvalidPacketHeader:
            return "INVALID_PACKET_HEADER";
        case ErrorCode::InvalidPacketTag:
            return "INVALID_PACKET_TAG";
        case ErrorCode::InvalidPacketLength:
            return "INVALID_PACKET_LENGTH";
        case ErrorCode::LengthOverflow:
            return "LENGTH_OVERFLOW";
        case ErrorCode::BodyTooLarge:
            return "BODY_TOO_LARGE";
        case ErrorCode::TooManyPackets:
            return "TOO_MANY_PACKETS";
        case ErrorCode::TooManyPartialSegments:
            return "TOO_MANY_PARTIAL_SEGMENTS";
        case ErrorCode::PartialBodyNotAllowed:
            return "PARTIAL_BODY_NOT_ALLOWED";
        case ErrorCode::MalformedPacketBody:
            return "MALFORMED_PACKET_BODY";
        case ErrorCode::EFAIL_UNAUTHENTICATED_SED:
            return "EFAIL_UNAUTHENTICATED_SED";
        case ErrorCode::EFAIL_MULTIPLE_LITERAL_PACKETS:
            return "EFAIL_MULTIPLE_LITERAL_PACKETS";
        case ErrorCode::EFAIL_PLAINTEXT_ENCRYPTED_MIX:
            return "EFAIL_PLAINTEXT_ENCRYPTED_MIX";
        case ErrorCode::SEIPD_INVALID_VERSION:
            return "SEIPD_INVALID_VERSION";
        case ErrorCode::SEIPD_V1_MDC_REQUIRED:
            return "SEIPD_V1_MDC_REQUIRED";
        case ErrorCode::SEIPD_V2_INVALID_CIPHER:
            return "SEIPD_V2_INVALID_CIPHER";
        case ErrorCode::SEIPD_V2_INVALID_AEAD:
            return "SEIPD_V2_INVALID_AEAD";
        case ErrorCode::SEIPD_V2_INVALID_CHUNK_SIZE:
            return "SEIPD_V2_INVALID_CHUNK_SIZE";
        case ErrorCode::SEIPD_MALFORMED:
            return "SEIPD_MALFORMED";
        case ErrorCode::WEAK_CIPHER_ALGORITHM:
            return "WEAK_CIPHER_ALGORITHM";
        case ErrorCode::WEAK_HASH_ALGORITHM:
            return "WEAK_HASH_ALGORITHM";
        case ErrorCode::UnsupportedCompressionAlgorithm:
            return "UNSUPPORTED_COMPRESSION_ALGORITHM";
        case ErrorCode::CompressedDataLimitExceeded:
            return "COMPRESSED_DATA_LIMIT_EXCEEDED";
        case ErrorCode::CompressedDataCorrupt:
            return "COMPRESSED_DATA_CORRUPT";
        case ErrorCode::CompressionRecursionLimit:
            return "COMPRESSION_RECURSION_LIMIT";
        case ErrorCode::InvalidPublicKeyPacket:
            return "INVALID_PUBLIC_KEY_PACKET";
        case ErrorCode::UnsupportedKeyVersion:
            return "UNSUPPORTED_KEY_VERSION";
        case ErrorCode::UnsupportedKeyAlgorithm:
            return "UNSUPPORTED_KEY_ALGORITHM";
        case ErrorCode::FingerprintLengthOverflow:
            return "FINGERPRINT_LENGTH_OVERFLOW";
        case ErrorCode::InvalidSignaturePacket:
            return "INVALID_SIGNATURE_PACKET";
        case ErrorCode::InvalidSignatureSubpacket:
            return "INVALID_SIGNATURE_SUBPACKET";
        case ErrorCode::UnhashedCriticalSubpacket:
            return "UNHASHED_CRITICAL_SUBPACKET";
        case ErrorCode::MissingPrimaryKeyBindingSignature:
            return "MISSING_PRIMARY_KEY_BINDING_SIGNATURE";
        case ErrorCode::InvalidPrimaryKeyBindingSignature:
            return "INVALID_PRIMARY_KEY_BINDING_SIGNATURE";
        case ErrorCode::InvalidSubkeyBindingSignature:
            return "INVALID_SUBKEY_BINDING_SIGNATURE";
        case ErrorCode::OrphanSubkey:
            return "ORPHAN_SUBKEY";
        case ErrorCode::SignatureWithoutKey:
            return "SIGNATURE_WITHOUT_KEY";
    }
    return "UNKNOWN_ERROR";
}

}  // namespace pgp
