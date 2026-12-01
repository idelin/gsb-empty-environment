#include "zns/types.hpp"

namespace zns {

const char* errorCodeName(ErrorCode code) noexcept {
    switch (code) {
        case ErrorCode::InvalidArgument:
            return "InvalidArgument";
        case ErrorCode::OutOfRange:
            return "OutOfRange";
        case ErrorCode::DeviceError:
            return "DeviceError";
        case ErrorCode::CorruptMetadata:
            return "CorruptMetadata";
        case ErrorCode::GeometryMismatch:
            return "GeometryMismatch";
        case ErrorCode::ZoneNotFound:
            return "ZoneNotFound";
        case ErrorCode::ZoneStateConflict:
            return "ZoneStateConflict";
        case ErrorCode::OpenZoneLimit:
            return "OpenZoneLimit";
        case ErrorCode::ActiveZoneLimit:
            return "ActiveZoneLimit";
        case ErrorCode::ZoneFull:
            return "ZoneFull";
        case ErrorCode::ZoneBusy:
            return "ZoneBusy";
        case ErrorCode::ZoneHasValidData:
            return "ZoneHasValidData";
        case ErrorCode::MappingNotFound:
            return "MappingNotFound";
        case ErrorCode::NoEvictableZone:
            return "NoEvictableZone";
        case ErrorCode::MetadataFull:
            return "MetadataFull";
        case ErrorCode::InvariantViolation:
            return "InvariantViolation";
    }
    return "UnknownError";
}

void throwError(ErrorCode code, const std::string& message) {
    throw ZnsError(code, message);
}

}  // namespace zns
