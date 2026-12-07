#pragma once

#include "dukpt_aes/bytes.hpp"

#include <cstddef>
#include <cstdint>

namespace dukpt {

Bytes aes_cmac(ByteView key, ByteView message);
Bytes aes_cmac(ByteView key, ByteView message, std::size_t tag_length);

bool aes_cmac_verify(ByteView key, ByteView message, ByteView tag);

}  // namespace dukpt
