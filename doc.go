// Package aceoscore implements the Resource Server (RS) side of the
// ACE-OAuth framework (RFC 9200) with the OSCORE profile (RFC 9203) for a Go
// edge gateway, using only the Go standard library.
//
// It provides two cooperating layers:
//
//   - CWT verification: ParseClaims decodes the CBOR Web Token claims set
//     (RFC 8392) and Claims.Validate enforces iss/aud/exp/nbf, the cti
//     replay cache, scope and the cnf.osc OSCORE_Input_Material
//     (RFC 9203 §3.2) with strict algorithm allow-lists and no silent
//     weak-default fallback.
//   - OSCORE context negotiation: Gateway.Establish handles the
//     application/ace+cbor /authz-info exchange (labels 1/40/43 request and
//     42/44 response), validates N1/N2 length and ID uniqueness, composes
//     Master Salt = salt || N1 || N2 (RFC 9203 §4.3) and derives the RS
//     Sender Key, Recipient Key and Common IV with the RFC 8613 §3.2.1
//     HKDF info structure. The resulting SecurityContext is bound to the
//     token scope and expiry and owns a sliding bitmap Partial IV replay
//     window (RFC 8613 §3.2.2).
//
// CBOR encoding/decoding is implemented in-package (cbor.go). COSE signature
// verification and decryption are not linked to any external library: the
// caller supplies a CWTProtector implementation (an HMAC COSE_Sign1 helper
// is included for tests and as a reference). The actual AEAD protect/unprotect
// of OSCORE messages can likewise use ContextSnapshot keying material with
// the caller's crypto stack; GuardRequest performs scope and Partial IV
// replay checks for incoming requests.
//
// Security invariants enforced: strict audience and time validation; cti
// anti-replay; mandatory, explicit, allow-listed algorithms; non-empty
// minimum-length nonces; Sender ID/Recipient ID inequality and cross-context
// ID collision rejection; scope token authorization; immediate context
// expiry/revocation; and sliding-window Partial IV rejection of replays and
// out-of-window sequence numbers.
package aceoscore
