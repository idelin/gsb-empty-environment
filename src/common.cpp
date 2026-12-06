#include "rail50159/common.hpp"

namespace rail50159 {

std::string errorText(ErrorCode code) {
    switch (code) {
        case ErrorCode::Ok: return "ok";
        case ErrorCode::InvalidArgument: return "invalid argument";
        case ErrorCode::KeyTooShort: return "pre-shared key is too short";
        case ErrorCode::FrameTooShort: return "frame is shorter than fixed header";
        case ErrorCode::MagicMismatch: return "frame magic mismatch";
        case ErrorCode::VersionMismatch: return "unsupported frame version";
        case ErrorCode::HeaderLengthMismatch: return "unsupported header length";
        case ErrorCode::TruncatedFrame: return "truncated frame";
        case ErrorCode::CrcMismatch: return "32-bit safety code mismatch";
        case ErrorCode::MacMismatch: return "HMAC-SHA-256 authentication tag mismatch";
        case ErrorCode::DowngradeRejected: return "cryptographic authentication downgrade rejected";
        case ErrorCode::UnsupportedAuthSuite: return "unsupported authentication suite";
        case ErrorCode::UnknownFrameType: return "unknown frame type";
        case ErrorCode::SenderIdMismatch: return "sender ETCS_ID does not match configured peer";
        case ErrorCode::ReceiverIdMismatch: return "receiver ETCS_ID does not match local endpoint";
        case ErrorCode::ConnectionMismatch: return "connection instance mismatch";
        case ErrorCode::ReflectionDetected: return "reflected frame from this endpoint detected";
        case ErrorCode::HandshakeStateInvalid: return "handshake is not valid in current state";
        case ErrorCode::HandshakeNonceMismatch: return "handshake nonce verification failed";
        case ErrorCode::ChannelNotConnected: return "channel is not connected";
        case ErrorCode::ChannelClosed: return "channel is closed";
        case ErrorCode::CloseStateInvalid: return "close frame is not valid in current state";
        case ErrorCode::CloseNonceMismatch: return "close acknowledgment nonce mismatch";
        case ErrorCode::SequenceReplay: return "sequence number replay or wrap reuse detected";
        case ErrorCode::SequenceDuplicate: return "duplicate sequence number inside receive window";
        case ErrorCode::SequenceOld: return "sequence number is before receive window";
        case ErrorCode::SequenceWindowOverflow: return "sequence number is beyond receive window";
        case ErrorCode::TimestampExpired: return "frame timestamp exceeds T_max";
        case ErrorCode::FutureTimestamp: return "frame timestamp is too far in the future";
        case ErrorCode::RttExceeded: return "echoed round-trip time exceeds T_max";
        case ErrorCode::EchoTimestampUnknown: return "echo timestamp is not from an outstanding local frame";
        case ErrorCode::PayloadTooShort: return "payload is shorter than required";
        case ErrorCode::InternalError: return "internal library error";
    }
    return "unknown error";
}

Error makeError(ErrorCode code, std::string message) {
    Error error;
    error.code = code;
    error.message = message.empty() ? errorText(code) : std::move(message);
    return error;
}

}  // namespace rail50159
