#include "tdisp/tdisp_types.hpp"

#include <cstdio>

namespace tdisp {

const char* toString(TdiState state) noexcept {
    switch (state) {
        case TdiState::Insecure:
            return "Insecure";
        case TdiState::Locked:
            return "Locked";
        case TdiState::Running:
            return "Running";
        case TdiState::Error:
            return "Error";
    }
    return "Unknown";
}

const char* toString(TdispStatus status) noexcept {
    switch (status) {
        case TdispStatus::Ok:
            return "Ok";
        case TdispStatus::InvalidArgument:
            return "InvalidArgument";
        case TdispStatus::UnknownInterface:
            return "UnknownInterface";
        case TdispStatus::InterfaceAlreadyRegistered:
            return "InterfaceAlreadyRegistered";
        case TdispStatus::InterfaceStillBound:
            return "InterfaceStillBound";
        case TdispStatus::InvalidStateTransition:
            return "InvalidStateTransition";
        case TdispStatus::RejectedInErrorState:
            return "RejectedInErrorState";
        case TdispStatus::WrongTenant:
            return "WrongTenant";
        case TdispStatus::InvalidTenant:
            return "InvalidTenant";
        case TdispStatus::ConfigDigestMissing:
            return "ConfigDigestMissing";
        case TdispStatus::ConfigDigestMismatch:
            return "ConfigDigestMismatch";
        case TdispStatus::StaleReportSequence:
            return "StaleReportSequence";
        case TdispStatus::MmioRangeEmpty:
            return "MmioRangeEmpty";
        case TdispStatus::MmioRangeOverflow:
            return "MmioRangeOverflow";
        case TdispStatus::MmioRangeNotPowerOfTwo:
            return "MmioRangeNotPowerOfTwo";
        case TdispStatus::MmioRangeNotAligned:
            return "MmioRangeNotAligned";
        case TdispStatus::MmioOutOfBounds:
            return "MmioOutOfBounds";
        case TdispStatus::MmioSelfOverlap:
            return "MmioSelfOverlap";
        case TdispStatus::MmioBaselineMismatch:
            return "MmioBaselineMismatch";
        case TdispStatus::CrossTenantMmioConflict:
            return "CrossTenantMmioConflict";
    }
    return "UnknownStatus";
}

std::string toString(const TdiId& id) {
    char buffer[64];
    std::snprintf(buffer, sizeof(buffer),
                  "%04x:%02x:%02x.%02x/tdi%u", id.segment, id.bus,
                  id.device, id.function, id.interfaceIndex);
    return std::string(buffer);
}

bool isZero(const ConfigDigest& digest) noexcept {
    for (uint8_t byte : digest) {
        if (byte != 0) {
            return false;
        }
    }
    return true;
}

std::string toHex(const ConfigDigest& digest) {
    static const char kHex[] = "0123456789abcdef";
    std::string result;
    result.reserve(digest.size() * 2);
    for (uint8_t byte : digest) {
        result.push_back(kHex[byte >> 4]);
        result.push_back(kHex[byte & 0x0Fu]);
    }
    return result;
}

}  // namespace tdisp
