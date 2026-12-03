// Package dane implements DANE (DNS-Based Authentication of Named Entities)
// TLSA verification for TLS handshake layers, following RFC 6698 and
// RFC 7671.
//
// The package depends only on the Go standard library. DNS resolution and
// DNSSEC validation sit at the boundary: a TLSA RecordSet is trusted only
// when its DNSSEC validation state is secure (RecordSet.DNSSECSecure). The
// bundled DNSResolver speaks the minimal DNS wire protocol for TLSA (type
// 52) and honours the AD bit set by a DNSSEC-validating resolver; callers
// that run their own DNSSEC validator can instead construct RecordSet
// values directly or implement TLSAFetcher.
//
// Verification policy:
//
//   - DNSSEC validation of the TLSA RRset is a mandatory prerequisite;
//     an unvalidated RRset is rejected (ErrDNSSECNotValidated).
//   - Each usable TLSA record is evaluated by its (Usage, Selector,
//     MatchingType) combination against the presented certificate chain.
//   - Usage 3 (DANE-EE) binds the end-entity certificate directly and
//     requires no PKIX path validation.
//   - Usage 1 (PKIX-EE) binds the end-entity and additionally requires a
//     successful PKIX path validation.
//   - Usage 2 (DANE-TA) binds a CA that anchors the presented chain; the
//     chain is validated with that CA as the trust anchor.
//   - Usage 0 (PKIX-TA) constrains a CA in a PKIX-validated path.
//   - When one or more DNSSEC-secure usable TLSA records exist but none
//     authenticates the chain, verification fails hard and never falls
//     back to ordinary PKIX trust (anti-downgrade, RFC 6698 Section 4.1:
//     "the TLS client MUST abort the handshake").
//
// The typical handshake integration is:
//
//	rs, err := dane.NewDNSResolver("127.0.0.1:53").FetchTLSA(ctx,
//	    dane.TLSAOwnerName(host, 443, "tcp"))
//	...
//	decision, err := dane.Authenticate(rs, cs.PeerCertificates,
//	    dane.Options{ServerName: host})
package dane
