#pragma once

#include "isa100/protocol.hpp"
#include "isa100/types.hpp"

#include <array>
#include <cstdint>

namespace isa100 {

// Full identity/timing context from which the 13-octet CCM* nonce is
// derived. source_short and subnet_id are carried in the authenticated
// layer header (AAD) and bound to the peer contract; eui64 and the timing
// field occupy the 13 nonce octets.
struct NonceContext {
    Layer layer = Layer::DataLink;
    std::array<Byte, 8> eui64{};          // source EUI-64, canonical wire order
    std::uint16_t source_short = 0;       // 16-bit source short address
    std::uint16_t subnet_id = 0;           // 16-bit subnet ID
    std::uint64_t asn = 0;                 // DLL: 40-bit Absolute Slot Number
    std::uint32_t time_counter = 0;        // TL: 32-bit transport time counter
};

// Domain marker placed in the first timing octet of transport-layer nonces
// so DL ASN and TL counter spaces can never produce the same 13-byte nonce.
inline constexpr Byte kTransportTimingMarker = 0x54; // 'T'

std::uint64_t eui64_to_u64(const std::array<Byte, 8>& eui64);
std::array<Byte, 8> u64_to_eui64(std::uint64_t eui64);

// Encode the 5-octet timing field shared by the wire header and the nonce.
// Data link: ASN as 40-bit big-endian.
// Transport: 0x54 marker followed by the 32-bit counter big-endian.
std::array<Byte, 5> encode_timing_block(const NonceContext& context);

// Build the 13-octet CCM* nonce: EUI-64[8] || timing[5].
std::array<Byte, kNonceBytes> build_nonce(const NonceContext& context);

// Range checks for the timing fields.
Status validate_nonce_context(const NonceContext& context);

} // namespace isa100
