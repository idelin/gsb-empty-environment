#include "wmbus/types.hpp"

namespace wmbus {

const char* errString(Err error) {
    switch (error) {
        case Err::Ok: return "ok";
        case Err::InvalidArgument: return "invalid argument";
        case Err::BufferTooShort: return "buffer too short for declared fields";
        case Err::BadLField: return "L-field does not match buffer length";
        case Err::BadAflLength: return "AFLL does not match AFL field layout";
        case Err::BadConfigField: return "configuration field inconsistent";
        case Err::LengthMismatch: return "length/count/buffer boundary mismatch";
        case Err::FrameTooLarge: return "frame exceeds 255-byte L-field range";
        case Err::UnsupportedSecurityMode: return "unsupported security mode";
        case Err::AflMissingMac: return "AFL MAC truncated or absent";
        case Err::AflUnsupportedFlag: return "unsupported AFL control flag";
        case Err::UnknownDevice: return "device not registered in policy table";
        case Err::ModeDowngrade: return "security mode downgrade blocked by policy";
        case Err::MissingAuthentication: return "required AFL authentication missing";
        case Err::NoUsableKey: return "no active key available for device";
        case Err::UnknownKeyVersion: return "KeyID/KeyVersion not provisioned";
        case Err::KeyRevoked: return "key version revoked";
        case Err::KeyInactive: return "key version not active";
        case Err::BadKeyLength: return "key must be exactly 16 bytes (AES-128)";
        case Err::BadMac: return "CMAC authentication tag mismatch";
        case Err::BadMarker: return "0x2F2F plaintext marker check failed";
        case Err::BadPadding: return "block padding validation failed";
        case Err::CryptoFailure: return "cryptographic operation failed";
        case Err::McrDuplicate: return "duplicate MCR message counter";
        case Err::McrRollback: return "MCR rollback outside reorder window";
        case Err::McrWrapLocked: return "MCR wrap reuse without re-keying";
        case Err::FragmentIdentityMismatch: return "fragment device identity mismatch";
        case Err::FragmentKeyVersionMismatch: return "fragment key version mismatch";
        case Err::FragmentMalformed: return "malformed fragment payload";
        case Err::FragmentSequenceGap: return "fragment sequence number gap";
        case Err::FragmentDuplicate: return "duplicate fragment";
        case Err::FragmentOverlap: return "fragment offset overlap";
        case Err::FragmentTooLarge: return "reassembled message exceeds limit";
        case Err::FragmentStateError: return "fragment state machine error";
    }
    return "unknown error";
}

const char* securityModeName(SecurityMode mode) {
    switch (mode) {
        case SecurityMode::Plain: return "mode0-plain";
        case SecurityMode::Mode5: return "mode5-aes-cbc";
        case SecurityMode::Mode7: return "mode7-cmac-cbc";
    }
    return "unknown-mode";
}

const char* keyStateName(KeyState state) {
    switch (state) {
        case KeyState::Active: return "active";
        case KeyState::Inactive: return "inactive";
        case KeyState::Revoked: return "revoked";
    }
    return "unknown";
}

std::string deviceKeyString(const DeviceAddress& address) {
    return address.identityHex();
}

} // namespace wmbus
