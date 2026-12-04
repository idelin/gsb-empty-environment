#pragma once

#include "whart/types.hpp"

#include <array>
#include <cstdint>

namespace whart_test {

/// Minimal software AES-128 used only by the unit tests.  The library itself
/// consumes only the host callback type.
void aes128_encrypt_block(const std::uint8_t key[16],
                          const std::uint8_t input[16],
                          std::uint8_t output[16]);

whart::Aes128Block make_aes128();

}  // namespace whart_test
