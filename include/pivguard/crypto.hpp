// Cryptographic primitive injection points.
//
// PIVGuard contains NO cryptographic implementation and links no third-party
// crypto library. The host middleware supplies verification callbacks backed by
// its own crypto stack (OpenSSL, platform CNG/Secure API, HSM or a PC/SC card
// reader). The library's security value is the strict message parsing,
// canonical transcript construction and session/state/policy enforcement;
// the callbacks only answer "does this signature verify over these exact bytes".
#pragma once

#include "pivguard/result.hpp"

#include <cstdint>
#include <functional>

namespace pivguard {

// Verifies the CHUID tag 0x3E asymmetric signature over the canonical signed
// region built from the 30/34/35 TLVs (tag order, excluding 3E itself).
// The caller binds the callback to the trusted CHUID issuer public key and the
// issuer algorithm it provisioned.
using ChuidSignatureVerifier =
    std::function<VerifyResult(const Bytes& canonicalSignedRegion,
                               const Bytes& chuidSignature)>;

// Verifies a GENERAL AUTHENTICATE tag 0x82 response signature.
//   algorithmId    : P1 (e.g. 0x07 RSA-2048, 0x11 ECC P-256, 0x14 ECC P-384)
//   keyReference  : P2 slot (0x9A/0x9C/0x9D PIN-protected, 0x9E card auth)
//   transcript     : canonical bytes signed by the card (the 80/81 TLV
//                    encodings inside the 7C template, in order)
//   signature      : the tag 0x82 response value
// The callback must verify against the public key associated with
// keyReference; this is the boundary that prevents a 9E response from being
// accepted as a 9A/9C response.
using GaResponseVerifier =
    std::function<VerifyResult(std::uint8_t algorithmId,
                               std::uint8_t keyReference,
                               const Bytes& transcript,
                               const Bytes& signature)>;

}  // namespace pivguard
