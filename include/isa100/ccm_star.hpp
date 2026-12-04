#pragma once

#include "isa100/types.hpp"

#include <array>

namespace isa100 {

// CCM* parameters for the ISA100.11a security contract:
//   - AES-128 key (16 octets)
//   - 13-octet nonce N, used with L = 2 (length field is 2 octets)
//   - associated data (DL/TL header + auxiliary security header)
//   - MIC length 4 / 8 / 16 octets (MIC-32 / MIC-64 / MIC-128), or 0
//   - encrypt_payload = false selects the MIC-only security levels
//     (the payload stays plaintext while the CBC-MAC tag is still appended).
struct CcmStarParams {
    std::array<Byte, kAes128KeyBytes> key{};
    std::array<Byte, kNonceBytes> nonce{};
    ByteSpan aad;
    std::size_t mic_len = 8;
    bool encrypt_payload = true;
};

// Seal a plaintext message.
// Returns protected data (ciphertext when encrypt_payload, otherwise the
// plaintext unchanged) immediately followed by the truncated MIC.
Result<Bytes> ccm_star_seal(const CcmStarParams& params, ByteSpan plaintext);

// Verify and open a buffer of protected_data || MIC.
// On success returns the recovered plaintext; on MIC mismatch returns
// ErrorCode::MicInvalid.
Result<Bytes> ccm_star_open(const CcmStarParams& params, ByteSpan protected_with_mic);

// Compute the raw CCM* MIC (first mic_len bytes of the masked CBC-MAC)
// over AAD and message. Exposed for protocol tests and key-role forgeries.
Result<Bytes> ccm_star_compute_mic(const CcmStarParams& params, ByteSpan message);

} // namespace isa100
