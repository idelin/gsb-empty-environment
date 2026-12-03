// Umbrella header for the scepauth SCEP registration authentication library.
//
// Usage (RA host):
//
//   #include "scep/scep.hpp"
//
//   scep::CryptoCallbacks crypto;
//   crypto.digest = [](const std::string& oid, scep::ByteView data,
//                      scep::Bytes& out) { /* OpenSSL EVP_Digest */ };
//   crypto.verify = [](const std::string& algOid, scep::ByteView tbs,
//                       scep::ByteView sig, scep::ByteView spki) { ... };
//   scep::ScepRaService ra(scep::RaConfig{}, std::move(crypto));
//   ra.addChallengePassword("one-time-enrollment-secret");
//   ra.addTrustAnchorDer(caCertDer);
//   ra.registerDeviceCertificateDer(oldDeviceCertDer);
//
//   scep::Decision decision = ra.handlePkcsReq(rawPkiMessageDer);
//   if (!decision.accepted) { /* map decision.code to SCEP failInfo */ }
//
// The library is C++17 only and has no third-party link dependencies.
#pragma once

#include "scep/common.hpp"
#include "scep/der.hpp"
#include "scep/models.hpp"
#include "scep/service.hpp"
