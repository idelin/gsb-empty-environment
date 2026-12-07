#pragma once

// nfcsec — embeddable, zero-third-party-dependency C++17 implementation of
// the NFC-SEC Secure Channel Protocol (SSE/SCH) profile described by
// ISO/IEC 18092 and ECMA-385/ECMA-386 (NFC-SEC-01), with a hardened
// AES-128-GCM + HMAC-SHA-256 cryptography profile.
//
// Include this single header to use the full library:
//
//   #include <nfcsec/nfcsec.hpp>
//
// All symbols live in namespace nfcsec.

#define NFCSEC_VERSION_MAJOR 1
#define NFCSEC_VERSION_MINOR 0
#define NFCSEC_VERSION_PATCH 0
#define NFCSEC_VERSION_STRING "1.0.0"

#include "nfcsec/bytes.hpp"
#include "nfcsec/crypto.hpp"
#include "nfcsec/error.hpp"
#include "nfcsec/pdu.hpp"
#include "nfcsec/session.hpp"
