#include "pkmv2/error.hpp"

namespace pkmv2 {

const char* toString(Error error) {
    switch (error) {
        case Error::Ok: return "ok";
        case Error::InvalidArgument: return "invalid argument";
        case Error::MessageTooShort: return "control message is too short";
        case Error::BadMagic: return "bad PKMv2 message magic";
        case Error::BadVersion: return "unsupported PKMv2 version";
        case Error::TrailingBytes: return "trailing bytes after control message";
        case Error::UnknownControlType: return "unknown PKMv2 control type";
        case Error::UnknownSa: return "unknown security association";
        case Error::InvalidState: return "invalid PKMv2 state";
        case Error::HandshakeOrder: return "handshake message received out of order";
        case Error::HandshakeIncomplete: return "SA-TEK handshake is incomplete";
        case Error::MessageRoleMismatch: return "control message is not valid for this role";
        case Error::MacInvalid: return "constant-time CMAC verification failed";
        case Error::AkidMismatch: return "AKID does not match engine key";
        case Error::RandomMismatch: return "BS_Random or MS_Random does not match transcript";
        case Error::SuiteMismatch: return "crypto suite was tampered or is not negotiated";
        case Error::TekEncodingInvalid: return "TEK offer encoding is invalid";
        case Error::KeyUnwrapFailed: return "TEK key wrapping authentication failed";
        case Error::EksInvalid: return "EKS value is invalid";
        case Error::EksUnknown: return "EKS slot is not installed";
        case Error::EksExpired: return "EKS slot has expired and was destroyed";
        case Error::EksRevoked: return "EKS slot was revoked";
        case Error::TekNotReady: return "no usable TEK slot";
        case Error::FrameInvalid: return "data frame encoding is invalid";
        case Error::PnReplay: return "replayed PN detected";
        case Error::PnOutsideWindow: return "PN is outside the replay window";
        case Error::PnExhausted: return "PN is near exhaustion; renegotiation required";
        case Error::RotationSequenceMismatch: return "Key-Request/Key-Reply sequence mismatch";
        case Error::NoAvailableEks: return "no non-revoked EKS is available";
        case Error::CryptoFailed: return "AES-CCM operation failed";
        case Error::Internal: return "internal PKMv2 engine error";
    }
    return "unknown error";
}

}  // namespace pkmv2
