#pragma once

// GSB embedded C++17 authentication library.
//
// ISO/IEC 11770-2 Mechanism 6 style three-pass mutual entity authentication
// with symmetric shared keys, bilateral 128-bit challenges, AES-128-GCM
// authenticated encryption, SHA-256/HKDF session key derivation and explicit
// key confirmation. Only the C++17 standard library is required.

#include "gsb/auth/auth_state.hpp"
#include "gsb/auth/aes128.hpp"
#include "gsb/auth/bytes.hpp"
#include "gsb/auth/error.hpp"
#include "gsb/auth/frames.hpp"
#include "gsb/auth/gcm.hpp"
#include "gsb/auth/kdf.hpp"
#include "gsb/auth/replay_cache.hpp"
#include "gsb/auth/rng_clock.hpp"
#include "gsb/auth/sha256.hpp"
