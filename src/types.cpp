#include "gsb/types.hpp"

#include <cstdio>
#include <cstring>
#include <chrono>
#include <random>

namespace gsb {

std::string Uuid::to_string() const {
    char buffer[37];
    std::snprintf(buffer, sizeof(buffer),
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-"
                  "%02x%02x%02x%02x%02x%02x",
                  bytes[0], bytes[1], bytes[2], bytes[3],
                  bytes[4], bytes[5], bytes[6], bytes[7],
                  bytes[8], bytes[9], bytes[10], bytes[11],
                  bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buffer);
}

namespace {
int hexNibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
} // namespace

bool Uuid::parse(const std::string& text, Uuid& out) {
    uint8_t nibbles[32];
    std::size_t count = 0;
    for (char c : text) {
        if (c == '-' || c == ' ' || c == '{' || c == '}') continue;
        int value = hexNibble(c);
        if (value < 0 || count >= 32) return false;
        nibbles[count++] = static_cast<uint8_t>(value);
    }
    if (count != 32) return false;
    for (std::size_t i = 0; i < 16; ++i) {
        out.bytes[i] = static_cast<uint8_t>((nibbles[2 * i] << 4) |
                                           nibbles[2 * i + 1]);
    }
    return true;
}

const char* securityLevelName(SecurityLevel level) {
    switch (level) {
        case SecurityLevel::None: return "SL0 (None)";
        case SecurityLevel::UserAuthorization: return "SL1 (User Authorization)";
        case SecurityLevel::SecureConnect: return "SL2 (Secure Connect)";
        case SecurityLevel::DisplayPortOnly: return "SL3 (DisplayPort Only)";
    }
    return "SL?";
}

const char* securityLevelShort(SecurityLevel level) {
    switch (level) {
        case SecurityLevel::None: return "SL0";
        case SecurityLevel::UserAuthorization: return "SL1";
        case SecurityLevel::SecureConnect: return "SL2";
        case SecurityLevel::DisplayPortOnly: return "SL3";
    }
    return "SL?";
}

const char* sleepStateName(SleepState state) {
    return state == SleepState::S3 ? "S3" : "S4";
}

const char* errorMessage(Error error) {
    switch (error) {
        case Error::Ok: return "ok";
        case Error::InvalidArgument: return "invalid argument";
        case Error::RouteHighBytesNonZero:
            return "route string high unused bytes (bits 48-63) must be zero";
        case Error::RouteNonContiguous:
            return "route string port bytes must form a contiguous prefix";
        case Error::RouteDepthExceeded:
            return "route depth exceeds maximum of 6";
        case Error::InvalidRoute: return "invalid route string";
        case Error::DromNullPointer: return "DROM data pointer is null";
        case Error::DromTruncatedHeader:
            return "DROM image is shorter than the fixed header";
        case Error::DromBadMagic: return "DROM magic mismatch";
        case Error::DromUnsupportedVersion:
            return "DROM format version is not supported";
        case Error::DromBadHeaderLength:
            return "DROM header length is invalid";
        case Error::DromLengthTooSmall:
            return "DROM total length is smaller than the header";
        case Error::DromTruncatedImage:
            return "DROM declared length exceeds the supplied buffer (truncated)";
        case Error::DromBadPayload:
            return "DROM payload length crosses the image boundary";
        case Error::DromCrcMismatch: return "DROM CRC-32C verification failed";
        case Error::AlreadyAttached: return "router route is already attached";
        case Error::NotFound: return "no router at the given route string";
        case Error::Sl3PcieBlocked:
            return "SL3 (DisplayPort Only) rejects PCIe tunnel creation";
        case Error::NotApproved:
            return "device (RouteString, UUID) has no explicit user approval";
        case Error::AncestorNotAuthorized:
            return "an ancestor router has no active PCIe authorization";
        case Error::ChallengeNotStarted:
            return "SL2 challenge has not been started for this router";
        case Error::ChallengeNotCompleted:
            return "SL2 mutual challenge verification is not complete";
        case Error::ChallengeStateInvalid:
            return "SL2 challenge session is in an invalid state";
        case Error::ChallengeReplayed:
            return "SL2 challenge response was replayed or session already consumed";
        case Error::ChallengeMismatch:
            return "SL2 HMAC proof does not match the bound transcript/key";
        case Error::UnknownChallengeSession:
            return "SL2 challenge session id is unknown or was invalidated";
        case Error::DeviceKeyNotRegistered:
            return "no 32-byte device key registered for the device UUID";
        case Error::Sleeping:
            return "connection manager is suspended; resume before arbitration";
        case Error::AclFull: return "Pre-boot ACL is full (capacity 16)";
        case Error::AclDenied:
            return "device is not present in the Pre-boot ACL";
        case Error::PrebootIommuGate:
            return "pre-boot/IOMMU gate denies HopID allocation";
        case Error::HopPoolExhausted:
            return "no PCIe HopID available in range 8-15";
        case Error::HopIdReserved:
            return "HopID 0 is the reserved control channel";
        case Error::HopIdOutOfRange:
            return "HopID must be in the PCIe adapter range 8-15";
        case Error::HopIdAlreadyAllocated:
            return "HopID is already allocated";
        case Error::HopIdNotAllocated:
            return "HopID is not currently allocated";
    }
    return "unknown error";
}

void SystemRandomSource::fill(uint8_t* destination, std::size_t length) {
    static thread_local std::mt19937_64 rng(
        static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count()) ^
        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&rng)) ^
        static_cast<uint64_t>(std::random_device{}()));

    std::size_t offset = 0;
    while (offset + sizeof(uint64_t) <= length) {
        uint64_t value = rng();
        std::memcpy(destination + offset, &value, sizeof(value));
        offset += sizeof(value);
    }
    if (offset < length) {
        uint64_t value = rng();
        std::memcpy(destination + offset, &value, length - offset);
    }
}

} // namespace gsb
