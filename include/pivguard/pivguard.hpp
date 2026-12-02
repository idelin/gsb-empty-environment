// PIVGuard umbrella header.
//
// A zero-third-party-dependency C++17 static library for strict parsing and
// verification of NIST SP 800-73-4 PIV CHUID and GENERAL AUTHENTICATE
// messages, with a single-card session state machine and slot/algorithm policy.
//
// Typical embedding flow:
//   pivguard::PivSession session;
//   session.handleSelectResponse(card.transmit(session.buildSelectAidCommand()));
//   session.handleVerifyResponse(card.transmit(session.buildVerifyPinCommand("123456")));
//   pivguard::GaRequest req; req.challenge = freshChallenge; req.mutual = true;
//   req.witness = freshWitness;
//   Bytes command; session.beginGeneralAuthenticate(req, command);
//   auto result = session.handleGeneralAuthenticateResponse(
//       card.transmit(command), myGaVerifier, &outcome);
#pragma once

#include "pivguard/apdu.hpp"
#include "pivguard/ber_tlv.hpp"
#include "pivguard/chuid.hpp"
#include "pivguard/crypto.hpp"
#include "pivguard/fascn.hpp"
#include "pivguard/piv_policy.hpp"
#include "pivguard/piv_session.hpp"
#include "pivguard/result.hpp"
