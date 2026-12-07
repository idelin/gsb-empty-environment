#pragma once

/// Zero-dependency C++17 Zigbee Smart Energy CBKE authentication library.
///
/// Native components: NIST P-256 compression/decompression, Jacobian
/// scalar multiplication, SHA-256 and HMAC-SHA-256. Parses big-endian
/// binary ECQV implicit certificates and reconstructs Q_U = e*P_U + Q_CA.
/// Models the four-step CBKE mutual handshake (Initiate Key Establishment,
/// Ephemeral Data, Confirm Key Data MacU/MacV) with ECMQV + HKDF-SHA-256
/// key derivation and constant-time confirmation verification.

#include "cbke/common.hpp"
#include "cbke/sha256.hpp"
#include "cbke/hmac_sha256.hpp"
#include "cbke/rng.hpp"
#include "cbke/p256.hpp"
#include "cbke/ecqv.hpp"
#include "cbke/ecmqv.hpp"
#include "cbke/session.hpp"
