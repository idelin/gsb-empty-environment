// Package brski verifies RFC 8366 "voucher" documents used by BRSKI
// (RFC 8995) zero-touch device onboarding.
//
// The package depends only on the Go standard library. It implements the
// security invariants required of a bootstrap verification host:
//
//   - Strict parsing of the ietf-voucher:voucher JSON encoding: unknown
//     fields, duplicate object keys and trailing bytes are rejected, and
//     every field is validated against the RFC 8366 schema.
//   - Binding of the voucher serial-number (and optional idevid-issuer
//     Authority Key Identifier) to the Pledge's IDevID certificate.
//   - Anchoring of the current Registrar TLS certificate chain to the
//     voucher's pinned-domain-cert, blocking a hijacked/fake Registrar.
//   - Real-time nonce freshness: the voucher nonce must be at least 16
//     bytes, match the Pledge session nonce in constant time, and is
//     consumed once to defeat replay; nonce-less offline downgrades are
//     rejected under the real-time policy.
//   - Validity window created-on <= now < expires-on, the rule that a
//     voucher must carry at least a nonce or an expires-on, and a
//     configurable minimum assertion level (verified > logged > proximity).
//
// The outer voucher signature is never verified inside this package: the
// host supplies a SignatureFunc callback that checks the envelope signature
// (CMS SignedData, JWS, COSE or a raw signature) against its pre-provisioned
// MASA trust anchors.
//
// Typical usage:
//
//	verifier := brski.New(myMASAAnchorSignatureCallback, brski.DefaultPolicy())
//	report, err := verifier.Verify(&brski.Request{
//	    VoucherJSON:    voucherJSONBytes,
//	    OuterSignature: envelopeSignatureBytes,
//	    IDevID:         pledgeIDevIDCertificate,
//	    RegistrarChain: tlsConnectionState.PeerCertificates,
//	    ExpectedNonce:  pledgeGeneratedNonce,
//	})
package brski
