#pragma once

#include "ti/secure/byte_view.hpp"
#include "ti/secure/error.hpp"
#include "ti/secure/result.hpp"

#include <cstdint>

namespace ti::secure {

struct FirmwareView {
    ByteView certificate;
    ByteView payload;
};

// Header format (little-endian):
//   u8  magic[4] = "TIHS"
//   u32 version = 1
//   u32 header_size >= 32
//   u32 certificate_offset
//   u32 certificate_length
//   u32 payload_offset
//   u32 payload_length
//   u32 reserved_flags = 0
//
// If the magic is absent, a single strict DER certificate at offset zero is
// accepted and the remaining bytes are treated as the payload.
Result<FirmwareView> extract_firmware(ByteView image);

}  // namespace ti::secure
