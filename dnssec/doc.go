// Package dnssec implements an offline, standard-library-only DNSSEC validator
// for raw DNS wire messages.
//
// It parses DNS headers, questions, and Answer/Authority/Additional RRs with
// bounds-checked compression-pointer expansion. It reconstructs RFC 4034
// canonical RRset signing input, verifies DS -> DNSKEY -> RRSIG chains using
// crypto/rsa, crypto/ecdsa, and crypto/ed25519, and validates RFC 5155 NSEC3
// NXDOMAIN and NODATA proofs including cyclic hash intervals and iteration
// limits.
//
// Typical verification flow:
//
//	anchor, err := dnssec.DSAnchorFromRR(dsRR)
//	if err != nil { log.Fatal(err) }
//	v := dnssec.NewVerifier(anchor).WithNow(time.Now())
//	report, err := v.VerifyRaw(wireResponse, nil)
//	if err != nil || !report.Secure {
//	    // fail closed / return SERVFAIL or an insecure-status decision
//	}
//
// The package never imports a third-party DNS library and performs no network
// access.
package dnssec
