#include "sshv/error.hpp"

namespace sshv {

const char* errorToString(Error error) noexcept {
    switch (error) {
        case Error::Ok:
            return "ok";
        case Error::InvalidArgument:
            return "invalid argument";
        case Error::VersionLineTooLong:
            return "SSH version identification line exceeds 255 bytes";
        case Error::VersionMalformed:
            return "malformed SSH version identification line";
        case Error::VersionDowngrade:
            return "SSH-1.x protocol downgrade rejected (SSH-2.0 required)";
        case Error::TooManyPreludeLines:
            return "too many non-protocol lines before SSH version line";
        case Error::PreludeBufferTooLarge:
            return "pre-version buffer exceeds configured limit";
        case Error::PacketHeaderTruncated:
            return "SSH packet header truncated";
        case Error::PacketLengthTooLarge:
            return "SSH packet_length exceeds maximum";
        case Error::PacketLengthInvalid:
            return "SSH packet_length is invalid";
        case Error::PaddingLengthTooShort:
            return "SSH padding_length is less than 4";
        case Error::PaddingLengthInvalid:
            return "SSH padding_length does not fit packet_length";
        case Error::PaddingAlignment:
            return "SSH frame length is not aligned to the block size";
        case Error::PacketTruncated:
            return "SSH packet body truncated";
        case Error::KexInitTruncated:
            return "SSH_MSG_KEXINIT is truncated";
        case Error::KexInitMalformed:
            return "SSH_MSG_KEXINIT is malformed";
        case Error::WeakAlgorithmDetected:
            return "disabled weak SSH algorithm detected";
        case Error::FirstPacketNotKexInit:
            return "Terrapin prefix attack: first binary packet is not SSH_MSG_KEXINIT";
        case Error::ForbiddenMessageBeforeNewKeys:
            return "Terrapin strict KEX violation: forbidden control message before NEWKEYS";
        case Error::UnexpectedMessageOrder:
            return "unexpected SSH message order in strict KEX window";
        case Error::SequenceDiscontinuity:
            return "SSH sequence number discontinuity";
        case Error::SequenceNotReset:
            return "strict KEX sequence numbers were not reset to zero after NEWKEYS";
        case Error::StrictKexNotNegotiated:
            return "strict KEX markers were not jointly negotiated";
        case Error::ExtInfoStripped:
            return "negotiated SSH_MSG_EXT_INFO was stripped before the first encrypted message";
        case Error::ExtInfoMissing:
            return "negotiated SSH_MSG_EXT_INFO never arrived";
        case Error::StreamEnded:
            return "SSH stream ended";
    }
    return "unknown error";
}

}  // namespace sshv
