#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

#include "rail50159/common.hpp"
#include "rail50159/frame.hpp"

namespace rail50159 {

class FrameCodec {
public:
    explicit FrameCodec(Bytes key);
    explicit FrameCodec(const std::string& key);

    const Bytes& key() const noexcept;

    // Produces a fixed-header frame with CRC-32 and mandatory HMAC-SHA-256.
    Bytes seal(const SecurityHeader& header_template, const Bytes& payload) const;
    Bytes seal(const SecurityHeader& header_template, const std::string& payload) const;

    // Structural parse plus CRC and HMAC verification. Non-HMAC suites are
    // rejected as authentication downgrade attempts.
    ErrorCode open(const Bytes& wire, DecodedFrame& decoded) const;

    // Parses fields without trust checks. Callers that need authentication
    // should use open().
    static ErrorCode parseWire(const Bytes& wire, SecurityHeader& header,
                               std::array<std::uint8_t, kMacSize>& mac, Bytes& payload);

    // Builds a structurally valid CRC-only frame. This exists for negative
    // tests and protocol downgrade diagnostics; SecureChannel never accepts it.
    static Bytes encodeCrcOnly(const SecurityHeader& header_template, const Bytes& payload);

private:
    Bytes key_;

    static Bytes buildFrame(const SecurityHeader& header_template, const Bytes& payload,
                            AuthSuite suite, const Bytes* mac_key);
};

}  // namespace rail50159
