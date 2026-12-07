#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "knxsecure/errors.hpp"
#include "knxsecure/types.hpp"

namespace knxsecure {

using Block = std::array<std::uint8_t, 16>;

/// Inputs bound into the two 128-bit KNX Data Secure counter blocks.
///
/// B0 (CBC-MAC IV):
///   [0..5]  SeqNo (48 bits, big endian)
///   [6..7]  source individual address
///   [8..9]  destination group / individual address
///   [10]    extended frame control byte (DAF, hop count, EFF)
///   [11]    TPCI octet (including APCI bits 9..8)
///   [12]    APCI low octet (0xF1 for secure services)
///   [13]    plaintext payload length
///   [14]    SCF
///   [15]    zero
///
/// Ctr0:
///   [0..5]  SeqNo
///   [6..7]  source address
///   [8..9]  destination address
///   [10]    extended frame control byte
///   [11..15] zero; the low 32 bits are used as the CCM block counter
struct NonceContext {
    std::uint16_t source = 0;
    std::uint16_t destination = 0;
    std::uint8_t control2 = 0;
    std::uint8_t tpci = 0x03;
    std::uint8_t scf = 0;
    std::uint64_t sequence = 0;
    std::size_t payloadLength = 0;
};

Block buildB0(const NonceContext& context);
Block buildCtr0(const NonceContext& context);

struct SealedPayload {
    Error error = Error::Ok;
    std::vector<std::uint8_t> body;
    std::uint32_t mac = 0;
};

/// KNX CCM seal: CBC-MAC over the plaintext followed by CTR encryption.
/// The authentication tag is truncated to 32 bits and encrypted with Ctr0.
SealedPayload seal(const Key& key, const NonceContext& context,
                   const std::vector<std::uint8_t>& plaintext,
                   bool confidentiality);

/// Verify and optionally decrypt a secure ASDU body.  On authentication
/// failure no plaintext is returned.
Error unseal(const Key& key, const NonceContext& context,
             const std::vector<std::uint8_t>& body, std::uint32_t mac,
             bool confidentiality, std::vector<std::uint8_t>& plaintext);

bool constantTimeEqual(const std::uint8_t* a, const std::uint8_t* b, std::size_t length);

}  // namespace knxsecure
