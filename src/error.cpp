#include "rot_verify/error.hpp"

namespace rot_verify {

const char* error_string(Error error) noexcept {
    switch (error) {
        case Error::Ok: return "ok";
        case Error::InvalidArgument: return "invalid argument";
        case Error::BufferTooSmall: return "manifest buffer smaller than fixed header";
        case Error::BadMagic: return "unknown or mismatched stage magic";
        case Error::UnsupportedStructVersion: return "unsupported manifest structure version";
        case Error::HeaderFieldInvalid: return "manifest header field is malformed";
        case Error::LengthMismatch: return "manifest length does not equal input buffer size";
        case Error::ImageTooLarge: return "manifest length exceeds on-chip quota";
        case Error::SignedRegionInvalid: return "signed_region_offset is out of range";
        case Error::MisalignedBoundary: return "code/entry boundary is not 4-byte aligned";
        case Error::CodeOutsideSignedRegion: return "code_start precedes signed_region_offset";
        case Error::CodeRangeInvalid: return "code_start/code_end ordering or bounds invalid";
        case Error::EntryPointOutOfRange: return "entry_point is outside [code_start, code_end)";
        case Error::ExtensionTableMalformed: return "extension table count/size inconsistent";
        case Error::ExtensionTableOutOfBounds: return "extension table lies outside image";
        case Error::ExtensionEntryTruncated: return "extension entry is truncated";
        case Error::ExtensionOutOfSignedRegion: return "extension payload outside signed region";
        case Error::ExtensionFlagsUnsupported: return "extension carries unsupported flag bits";
        case Error::UnknownCriticalExtension: return "unknown extension with critical flag";
        case Error::ExtensionOverlap: return "extension payloads overlap each other";
        case Error::ExtensionOverlapsCode: return "extension payload overlaps code segment";
        case Error::KeyIdOutOfRange: return "signing key id outside revocation bitmap";
        case Error::KeyRevoked: return "signing public key is fused revoked";
        case Error::LifecycleMismatch: return "manifest lifecycle mask does not match OTP lifecycle";
        case Error::SecurityVersionRollback: return "security_version below OTP minimum baseline";
        case Error::CrossStageVersionDowngrade: return "security version decreases across chain stages";
        case Error::SignatureInvalid: return "host asymmetric signature verification failed";
        case Error::CryptoCallbackFailed: return "host SHA-384 or signature callback failed";
        case Error::ChainEmpty: return "chain request contains no stages";
        case Error::ChainOrderViolation: return "stage ordering violates ROM/ROM_EXT|FMC/RT grammar";
        case Error::CdiMismatch: return "derived CDI does not match boot log declared CDI";
    }
    return "unknown error";
}

}  // namespace rot_verify
