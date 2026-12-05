#include "mioty/common.hpp"

#include <cctype>
#include <cstring>

namespace mioty {

std::uint16_t loadBe16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) |
                                      static_cast<std::uint16_t>(p[1]));
}

std::uint32_t loadBe32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void storeBe16(std::uint8_t* p, std::uint16_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[1] = static_cast<std::uint8_t>(value & 0xFFu);
}

void storeBe32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>((value >> 24) & 0xFFu);
    p[1] = static_cast<std::uint8_t>((value >> 16) & 0xFFu);
    p[2] = static_cast<std::uint8_t>((value >> 8) & 0xFFu);
    p[3] = static_cast<std::uint8_t>(value & 0xFFu);
}

bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b, std::size_t n) {
    std::uint8_t diff = 0;
    for (std::size_t i = 0; i < n; ++i) {
        diff = static_cast<std::uint8_t>(diff ^ static_cast<std::uint8_t>(a[i] ^ b[i]));
    }
    return diff == 0;
}

Bytes hexToBytes(const std::string& hex) {
    std::string clean;
    clean.reserve(hex.size());
    for (char c : hex) {
        if (c == ':' || c == '-' || c == ' ') continue;
        clean.push_back(c);
    }
    Bytes out;
    out.reserve(clean.size() / 2);
    for (std::size_t i = 0; i + 1 < clean.size(); i += 2) {
        auto nibble = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int hi = nibble(clean[i]);
        int lo = nibble(clean[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<std::uint8_t>((hi << 4) | lo));
    }
    return out;
}

std::string bytesToHex(const std::uint8_t* p, std::size_t n) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.resize(n * 2);
    for (std::size_t i = 0; i < n; ++i) {
        out[2 * i] = kDigits[p[i] >> 4];
        out[2 * i + 1] = kDigits[p[i] & 0x0F];
    }
    return out;
}

std::string bytesToHex(const Bytes& b) {
    return bytesToHex(b.data(), b.size());
}

std::string euiToHex(const Eui64& eui) {
    std::string out;
    out.reserve(23);
    for (std::size_t i = 0; i < eui.size(); ++i) {
        if (i != 0) out.push_back(':');
        static const char* kDigits = "0123456789abcdef";
        out.push_back(kDigits[eui[i] >> 4]);
        out.push_back(kDigits[eui[i] & 0x0F]);
    }
    return out;
}

Eui64 euiFromHex(const std::string& hex) {
    Bytes raw = hexToBytes(hex);
    Eui64 eui{};
    if (raw.size() == EUI64_SIZE) {
        std::memcpy(eui.data(), raw.data(), EUI64_SIZE);
    }
    return eui;
}

const char* errorToString(Error error) {
    switch (error) {
        case Error::Ok: return "ok";
        case Error::FrameTooShort: return "frame too short";
        case Error::FrameLengthMismatch: return "frame length mismatch";
        case Error::BadVersion: return "unsupported protocol version";
        case Error::UnknownFrameType: return "unknown frame type";
        case Error::ReservedBitsSet: return "reserved flag bits are non-zero";
        case Error::CmacInvalid: return "CMAC authentication tag invalid";
        case Error::PayloadTooLarge: return "payload exceeds maximum";
        case Error::UnknownEui: return "unknown EUI-64";
        case Error::AddressMappingMismatch: return "EUI-64/short-address mapping mismatch";
        case Error::DirectionReflection: return "cross-direction reflection rejected";
        case Error::SessionNotAttached: return "session is not attached";
        case Error::IllegalStateTransition: return "illegal session state transition";
        case Error::CounterReplay: return "packet counter replay";
        case Error::CounterTooOld: return "packet counter outside sliding window";
        case Error::CounterExhausted: return "packet counter exhausted (0xFFFFFFFF)";
        case Error::ReattachRequired: return "re-attachment required";
        case Error::FragmentTotalInvalid: return "invalid fragment total";
        case Error::FragmentIndexOutOfRange: return "fragment index out of range";
        case Error::FragmentLengthMismatch: return "fragment length mismatch";
        case Error::DuplicateFragment: return "duplicate fragment";
        case Error::DuplicateFragmentConflict: return "duplicate fragment with conflicting data";
        case Error::ReassemblyTimeout: return "reassembly timeout";
        case Error::BadKeyLength: return "key must be 16 bytes (AES-128)";
        case Error::BlockIndexOverflow: return "CTR block sequence number overflow";
        case Error::Internal: return "internal error";
    }
    return "unknown error";
}

} // namespace mioty
