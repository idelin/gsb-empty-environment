#pragma once

// Umbrella header for the zero-dependency DLMS/COSEM HLS-GMAC (Mechanism 5)
// C++17 verification library.
//
// Typical usage:
//   dlms::HlsGmacSession session(config);
//   session.ingest_aarq(aarq_bytes);
//   session.ingest_aare(aare_bytes);
//   session.ingest_pass3(pass3_frame);
//   session.ingest_pass4(pass4_frame);
//   auto action = session.authorize_client_request(breaker_frame);
//
// The AES-GCM primitive is injected via SessionConfig::gcm_open; the library
// never links or embeds a crypto provider.

#include "dlms/aarq.hpp"
#include "dlms/ber.hpp"
#include "dlms/common.hpp"
#include "dlms/constants.hpp"
#include "dlms/crypto.hpp"
#include "dlms/error.hpp"
#include "dlms/ic_tracker.hpp"
#include "dlms/security.hpp"
#include "dlms/session.hpp"
