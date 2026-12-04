#pragma once

#include "isa100/nonce.hpp"
#include "isa100/security_header.hpp"
#include "isa100/types.hpp"

namespace isa100::wire {

// Canonical reference frame envelope used by the engine tests and gateway
// demo. It mirrors the ISA100.11a layering: a DL/TL core header carrying
// addressing and timing, followed by the auxiliary security header, the
// protected payload and the trailing MIC.
//
//   offset  size  field
//   0       2     frame_length (BE u16, total frame including this field)
//   2       1     format version (0x10)
//   3       1     meta: high nibble Layer, low nibble FrameClass
//   4       2     subnet ID (BE)
//   6       2     source short address (BE)
//   8       8     source EUI-64 (wire order)
//   16      5     timing block (ASN-40 BE for DL; 0x54 + TC32 BE for TL)
//   21      var   auxiliary security header
//   var     var   protected payload (plaintext for MIC-only levels)
//   end-M   M     MIC (4/8/16 octets)

inline constexpr std::size_t kLengthFieldBytes = 2;
inline constexpr std::size_t kVersionOffset = 2;
inline constexpr std::size_t kMetaOffset = 3;
inline constexpr std::size_t kSubnetOffset = 4;
inline constexpr std::size_t kShortOffset = 6;
inline constexpr std::size_t kEuiOffset = 8;
inline constexpr std::size_t kTimingOffset = 16;
inline constexpr std::size_t kCoreHeaderBytes = 21;

Byte make_meta(Layer layer, FrameClass frame_class);

struct ParsedCoreHeader {
    Layer layer = Layer::DataLink;
    FrameClass frame_class = FrameClass::GenericData;
    NonceContext identity;
};

// Parse and validate the fixed core header of a declared frame span.
Result<ParsedCoreHeader> parse_core_header(ByteSpan frame);

// Serialize the 21-octet core header. The frame_length field at bytes 0..1
// is written as zero and must be patched by the caller once total size is
// known.
Bytes build_core_header(const NonceContext& identity, FrameClass frame_class);

} // namespace isa100::wire
