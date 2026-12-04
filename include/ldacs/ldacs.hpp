#pragma once

// Convenience umbrella header for the LDACS frame authentication library.
// All functionality is implemented with the C++17 standard library; no
// external cryptographic or networking dependencies are required.

#include "ldacs/aes128.hpp"
#include "ldacs/authenticator.hpp"
#include "ldacs/common.hpp"
#include "ldacs/frame.hpp"
#include "ldacs/gcm128.hpp"
#include "ldacs/handover.hpp"
#include "ldacs/hkdf.hpp"
#include "ldacs/hmac_sha256.hpp"
#include "ldacs/nonce.hpp"
#include "ldacs/replay_window.hpp"
#include "ldacs/sha256.hpp"
#include "ldacs/session.hpp"
