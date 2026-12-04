#pragma once

// krb_fast: zero-dependency C++17 offline arbitration library for the
// Kerberos FAST (RFC 6113) PA-FX-FAST pre-authentication envelope.
//
// Public entry points:
//   - krb_fast::verifyFastExchange()  one-shot request+reply arbitration
//   - krb_fast::verifyFastRequest() / verifyFastReply() staged verification
//   - krb_fast::ICryptoEngine         host-injected crypto contract
//   - krb_fast::SoftwareCrypto        optional dependency-free reference engine
//   - krb_fast::parse* / encode*      strict DER + Kerberos structure codecs

#include "krb_fast/bytes.hpp"
#include "krb_fast/crypto.hpp"
#include "krb_fast/der.hpp"
#include "krb_fast/kerberos.hpp"
#include "krb_fast/software_crypto.hpp"
#include "krb_fast/verifier.hpp"

#define KRB_FAST_VERSION_MAJOR 1
#define KRB_FAST_VERSION_MINOR 0
#define KRB_FAST_VERSION_PATCH 0
