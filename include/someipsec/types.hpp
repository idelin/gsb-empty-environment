#ifndef SOMEIPSEC_TYPES_HPP
#define SOMEIPSEC_TYPES_HPP

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace someipsec {

// Library wide error taxonomy. All parsing/verification routines report one
// of these stable codes so the gateway can emit structured audit records.
enum class SecError {
    Ok = 0,
    Truncated,           // Fewer bytes than the wire format requires.
    BadLength,           // SOME/IP Length field disagrees with the datagram.
    BadProtocolVersion,  // Protocol Version is not 0x01.
    BadMessageType,      // Reserved/unknown message type value.
    BadReturnCode,       // Return code illegal for the message type.
    BadTpHeader,         // TP reserved bits set or malformed TP field.
    TpOffsetUnaligned,   // TP offset is not 16-byte aligned.
    TpEmptySegment,      // A TP segment carries no payload.
    TpOverflow,          // Offset + size overflows the 32-bit TP budget.
    TpOverlap,           // New segment overlaps already received bytes.
    TpAfterLast,         // Segment appended after the final segment.
    TpBudgetExceeded,    // Fragment count or reassembled size budget hit.
    TpBadFirstOffset,    // First observed segment does not start at zero.
    TpStreamNotFound,    // Continuation without a matching open stream.
    SdBadLength,         // Entries/Options bounds do not fit the payload.
    SdBadReserved,       // SD reserved bytes are not zero.
    SdBadEntry,          // Entry array truncated or has a reserved type.
    SdBadOption,         // Option array truncated or length inconsistent.
    SdBadOptionIndex,    // Entry references options outside the array.
    SdBadTrailer,        // Freshness counter / authentication tag missing.
    UnknownSource,       // No key registered for the claimed Client ID.
    BadMac,              // HMAC-SHA-256 authentication failed.
    UnauthorizedOffer,   // OfferService not present in the policy table.
    Replay,              // Freshness/Session value reused after acceptance.
    BadSession,          // Session ID did not follow the sequence rules.
    RebootSequence,      // Reboot flag transitioned 1 -> 0 without reset.
    TrailingBytes        // Unconsumed bytes after strict parsing.
};

inline const char* toString(SecError error) noexcept {
    switch (error) {
        case SecError::Ok: return "Ok";
        case SecError::Truncated: return "Truncated";
        case SecError::BadLength: return "BadLength";
        case SecError::BadProtocolVersion: return "BadProtocolVersion";
        case SecError::BadMessageType: return "BadMessageType";
        case SecError::BadReturnCode: return "BadReturnCode";
        case SecError::BadTpHeader: return "BadTpHeader";
        case SecError::TpOffsetUnaligned: return "TpOffsetUnaligned";
        case SecError::TpEmptySegment: return "TpEmptySegment";
        case SecError::TpOverflow: return "TpOverflow";
        case SecError::TpOverlap: return "TpOverlap";
        case SecError::TpAfterLast: return "TpAfterLast";
        case SecError::TpBudgetExceeded: return "TpBudgetExceeded";
        case SecError::TpBadFirstOffset: return "TpBadFirstOffset";
        case SecError::TpStreamNotFound: return "TpStreamNotFound";
        case SecError::SdBadLength: return "SdBadLength";
        case SecError::SdBadReserved: return "SdBadReserved";
        case SecError::SdBadEntry: return "SdBadEntry";
        case SecError::SdBadOption: return "SdBadOption";
        case SecError::SdBadOptionIndex: return "SdBadOptionIndex";
        case SecError::SdBadTrailer: return "SdBadTrailer";
        case SecError::UnknownSource: return "UnknownSource";
        case SecError::BadMac: return "BadMac";
        case SecError::UnauthorizedOffer: return "UnauthorizedOffer";
        case SecError::Replay: return "Replay";
        case SecError::BadSession: return "BadSession";
        case SecError::RebootSequence: return "RebootSequence";
        case SecError::TrailingBytes: return "TrailingBytes";
    }
    return "Unknown";
}

// Result is intentionally compact: value on success, error code otherwise.
template <typename T>
class Result {
public:
    Result(T value) : value_(std::move(value)), error_(SecError::Ok) {}
    Result(SecError error) : value_(), error_(error) {}

    bool ok() const noexcept { return error_ == SecError::Ok; }
    explicit operator bool() const noexcept { return ok(); }
    SecError error() const noexcept { return error_; }

    const T& value() const& { return value_.value(); }
    T& value() & { return value_.value(); }
    T&& value() && { return std::move(value_.value()); }

private:
    std::optional<T> value_;
    SecError error_;
};

// void specialization for routines that only report success or an error.
template <>
class Result<void> {
public:
    Result() : error_(SecError::Ok) {}
    Result(SecError error) : error_(error) {}

    bool ok() const noexcept { return error_ == SecError::Ok; }
    explicit operator bool() const noexcept { return ok(); }
    SecError error() const noexcept { return error_; }

private:
    SecError error_;
};

using Byte = unsigned char;

}  // namespace someipsec

#endif
