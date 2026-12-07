#pragma once

#include <cstdint>

#include "calypso/common.hpp"

namespace calypso {

// Level 1: diversify the SAM/master key with the 8-byte card serial number.
// The construction is domain-separated AES-128-CBC with ISO 7816-4 0x80
// padding; the final CBC block is the diversified card key.
Key16 diversifyCardKey(const Key16& master_key, const Bytes& card_serial);

// Level 2: derive the per-session key from K_card and the Open Secure Session
// challenges, KIF and KVC. AES-128-CMAC provides a domain-separated KDF.
Key16 deriveSessionKey(const Key16& card_key, const Bytes& card_challenge,
                       const Bytes& sam_challenge, Byte kif, Byte kvc);

Key16 computeOpenSessionMac(const Key16& card_key, const Bytes& open_command_wire,
                            const Bytes& open_response_prefix);

Bytes buildOpenResponsePrefix(const Bytes& card_challenge, Byte kif, Byte kvc);

}  // namespace calypso
