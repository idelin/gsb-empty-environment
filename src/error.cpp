#include "u2f/error.hpp"

namespace u2f {

const char* error_name(Error error) noexcept {
    switch (error) {
    case Error::Ok:
        return "Ok";
    case Error::InvalidArgument:
        return "InvalidArgument";
    case Error::CallbackMissing:
        return "CallbackMissing";
    case Error::TruncatedFrame:
        return "TruncatedFrame";
    case Error::TrailingBytes:
        return "TrailingBytes";
    case Error::BadStatusWord:
        return "BadStatusWord";
    case Error::BadReservedByte:
        return "BadReservedByte";
    case Error::BadPublicKeyPoint:
        return "BadPublicKeyPoint";
    case Error::InvalidKeyHandleLength:
        return "InvalidKeyHandleLength";
    case Error::DerEncodingError:
        return "DerEncodingError";
    case Error::CertificateStructureError:
        return "CertificateStructureError";
    case Error::SignatureEncodingError:
        return "SignatureEncodingError";
    case Error::JsonParseError:
        return "JsonParseError";
    case Error::ClientDataMissingField:
        return "ClientDataMissingField";
    case Error::ClientDataTypMismatch:
        return "ClientDataTypMismatch";
    case Error::ChallengeMismatch:
        return "ChallengeMismatch";
    case Error::OriginMismatch:
        return "OriginMismatch";
    case Error::UserPresenceNotSet:
        return "UserPresenceNotSet";
    case Error::UserPresenceReservedBits:
        return "UserPresenceReservedBits";
    case Error::CounterEqualReplay:
        return "CounterEqualReplay";
    case Error::CounterRollback:
        return "CounterRollback";
    case Error::SignatureVerificationFailed:
        return "SignatureVerificationFailed";
    }
    return "UnknownError";
}

const char* error_description(Error error) noexcept {
    switch (error) {
    case Error::Ok:
        return "verification succeeded";
    case Error::InvalidArgument:
        return "verification options or inputs are invalid";
    case Error::CallbackMissing:
        return "ECDSA P-256 verification callback was not provided";
    case Error::TruncatedFrame:
        return "U2F response frame is shorter than its declared structure";
    case Error::TrailingBytes:
        return "unexpected trailing bytes after DER signature or status word";
    case Error::BadStatusWord:
        return "APDU status word is not 0x9000";
    case Error::BadReservedByte:
        return "registration frame reserved byte is not 0x05";
    case Error::BadPublicKeyPoint:
        return "P-256 public key is not a valid uncompressed 0x04 point";
    case Error::InvalidKeyHandleLength:
        return "key handle length disagrees with the frame bounds";
    case Error::DerEncodingError:
        return "malformed DER length delimiter or TLV structure";
    case Error::CertificateStructureError:
        return "attestation certificate DER does not contain a P-256 SPKI";
    case Error::SignatureEncodingError:
        return "ECDSA signature is not a strict DER SEQUENCE of two INTEGERs";
    case Error::JsonParseError:
        return "clientData is not valid JSON";
    case Error::ClientDataMissingField:
        return "clientData is missing typ, challenge or origin";
    case Error::ClientDataTypMismatch:
        return "clientData typ does not match the requested U2F flow";
    case Error::ChallengeMismatch:
        return "clientData challenge does not match the outstanding challenge";
    case Error::OriginMismatch:
        return "clientData origin is not the authorized FacetID";
    case Error::UserPresenceNotSet:
        return "user presence bit is not set; physical touch is required";
    case Error::UserPresenceReservedBits:
        return "userPresence byte has non-zero reserved high bits";
    case Error::CounterEqualReplay:
        return "counter equals the persisted counter; replay or cloned key suspected";
    case Error::CounterRollback:
        return "counter is lower than the persisted counter; key clone suspected";
    case Error::SignatureVerificationFailed:
        return "ECDSA P-256 callback rejected the reconstructed signed message";
    }
    return "unknown verification error";
}

} // namespace u2f
