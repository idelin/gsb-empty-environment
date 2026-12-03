#include "tcg_opal/types.hpp"

namespace tcg::opal {

const char* errorName(OpalError code) {
    switch (code) {
        case OpalError::Ok: return "Ok";
        case OpalError::TokenStreamEmpty: return "TokenStreamEmpty";
        case OpalError::TokenHeaderOutOfBounds: return "TokenHeaderOutOfBounds";
        case OpalError::TokenDataOutOfBounds: return "TokenDataOutOfBounds";
        case OpalError::InvalidTokenTag: return "InvalidTokenTag";
        case OpalError::TokenLengthOverflow: return "TokenLengthOverflow";
        case OpalError::TokenTypeMismatch: return "TokenTypeMismatch";
        case OpalError::TrailingTokenBytes: return "TrailingTokenBytes";
        case OpalError::BufferTruncated: return "BufferTruncated";
        case OpalError::InvalidComPacket: return "InvalidComPacket";
        case OpalError::UnsupportedComId: return "UnsupportedComId";
        case OpalError::ComPacketLengthMismatch: return "ComPacketLengthMismatch";
        case OpalError::InvalidPacket: return "InvalidPacket";
        case OpalError::PacketLengthMismatch: return "PacketLengthMismatch";
        case OpalError::InvalidSubPacket: return "InvalidSubPacket";
        case OpalError::SubPacketLengthMismatch: return "SubPacketLengthMismatch";
        case OpalError::FrameAlignment: return "FrameAlignment";
        case OpalError::NonZeroPadding: return "NonZeroPadding";
        case OpalError::NoControlSessionCommand: return "NoControlSessionCommand";
        case OpalError::SessionNotFound: return "SessionNotFound";
        case OpalError::SessionClosed: return "SessionClosed";
        case OpalError::SessionNotAuthenticated: return "SessionNotAuthenticated";
        case OpalError::InvalidSequence: return "InvalidSequence";
        case OpalError::SequenceReplay: return "SequenceReplay";
        case OpalError::BadCredentials: return "BadCredentials";
        case OpalError::AuthorityDenied: return "AuthorityDenied";
        case OpalError::AuthLockedOut: return "AuthLockedOut";
        case OpalError::InvalidLbaRange: return "InvalidLbaRange";
        case OpalError::RangeOverlap: return "RangeOverlap";
        case OpalError::RangeNotFound: return "RangeNotFound";
        case OpalError::RangeIdInUse: return "RangeIdInUse";
        case OpalError::GlobalRangeImmutableExtent: return "GlobalRangeImmutableExtent";
        case OpalError::RangeNotContained: return "RangeNotContained";
        case OpalError::RangeLimitExceeded: return "RangeLimitExceeded";
        case OpalError::RangeLocked: return "RangeLocked";
        case OpalError::MbrBounds: return "MbrBounds";
        case OpalError::MbrNotProvisioned: return "MbrNotProvisioned";
        case OpalError::MbrTampered: return "MbrTampered";
        case OpalError::MbrUnauthorized: return "MbrUnauthorized";
        case OpalError::UnknownCommand: return "UnknownCommand";
        case OpalError::MalformedCommand: return "MalformedCommand";
        case OpalError::InvalidArgument: return "InvalidArgument";
        case OpalError::InternalError: return "InternalError";
    }
    return "UnknownError";
}

std::string errorDescription(OpalError code) {
    switch (code) {
        case OpalError::Ok: return "operation succeeded";
        case OpalError::TokenStreamEmpty: return "token stream contains no tokens";
        case OpalError::TokenHeaderOutOfBounds: return "token header extends past the stream buffer";
        case OpalError::TokenDataOutOfBounds: return "token data extends past the stream buffer";
        case OpalError::InvalidTokenTag: return "token tag is not a supported TCG atom encoding";
        case OpalError::TokenLengthOverflow: return "token declared length exceeds supported range";
        case OpalError::TokenTypeMismatch: return "token value type does not match requested accessor";
        case OpalError::TrailingTokenBytes: return "bytes remain after parsing the token stream";
        case OpalError::BufferTruncated: return "frame buffer is shorter than the declared header";
        case OpalError::InvalidComPacket: return "ComPacket header violates the TCG layout";
        case OpalError::UnsupportedComId: return "ComID is not supported by this control plane";
        case OpalError::ComPacketLengthMismatch: return "ComPacket Length does not match available payload";
        case OpalError::InvalidPacket: return "Packet header violates the TCG layout";
        case OpalError::PacketLengthMismatch: return "Packet Length does not match available payload";
        case OpalError::InvalidSubPacket: return "SubPacket header or kind is invalid";
        case OpalError::SubPacketLengthMismatch: return "SubPacket Length does not match its payload";
        case OpalError::FrameAlignment: return "length field is not a multiple of four";
        case OpalError::NonZeroPadding: return "frame padding bytes are non-zero";
        case OpalError::NoControlSessionCommand: return "control session (zero ids) only accepts StartSession";
        case OpalError::SessionNotFound: return "no active session matches the packet session numbers";
        case OpalError::SessionClosed: return "session has been closed";
        case OpalError::SessionNotAuthenticated: return "session has not completed authentication";
        case OpalError::InvalidSequence: return "packet sequence number does not match the session expectation";
        case OpalError::SequenceReplay: return "packet sequence number was already consumed (replay)";
        case OpalError::BadCredentials: return "credential verification failed";
        case OpalError::AuthorityDenied: return "session authority is not permitted for this operation";
        case OpalError::AuthLockedOut: return "authority is locked after repeated authentication failures";
        case OpalError::InvalidLbaRange: return "LBA range is empty or overflows the address space";
        case OpalError::RangeOverlap: return "locking range overlaps another configured range";
        case OpalError::RangeNotFound: return "locking range id does not exist";
        case OpalError::RangeIdInUse: return "locking range id is already configured";
        case OpalError::GlobalRangeImmutableExtent: return "global range extent cannot be redefined";
        case OpalError::RangeNotContained: return "sub-range is not contained within the global range";
        case OpalError::RangeLimitExceeded: return "maximum number of sub-ranges exceeded";
        case OpalError::RangeLocked: return "operation conflicts with the current lock state";
        case OpalError::MbrBounds: return "MBR shadow access is outside the shadow image";
        case OpalError::MbrNotProvisioned: return "MBR shadow has not been provisioned";
        case OpalError::MbrTampered: return "MBR shadow integrity check failed";
        case OpalError::MbrUnauthorized: return "MBR shadow mutation requires an authenticated administrator";
        case OpalError::UnknownCommand: return "command identifier is not supported";
        case OpalError::MalformedCommand: return "command token stream is malformed";
        case OpalError::InvalidArgument: return "command parameter is invalid";
        case OpalError::InternalError: return "internal control-plane error";
    }
    return "unrecognized error";
}

std::string Status::describe() const {
    if (ok()) {
        return "Ok";
    }
    std::string result = errorName(code_);
    if (!message_.empty()) {
        result += ": ";
        result += message_;
    } else {
        result += ": ";
        result += errorDescription(code_);
    }
    return result;
}

} // namespace tcg::opal
