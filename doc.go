// Package bgpsec implements a pure-Go-standard-library joint verification
// library for BGPsec (RFC 8205, RFC 8208) and RPKI ROA (RFC 6482, RFC 6811).
//
// It is intended to run in the control plane of an Internet boundary router
// immediately before an external BGP-4 route is installed into the RIB. The
// entry point is [Guard.Check] (or the functional [VerifyRaw]/[Verify]):
//
//   - [ParseUpdate] decodes a raw BGP UPDATE frame: Withdrawn Routes, Path
//     Attributes (including MP_REACH_NLRI IPv4/IPv6 prefixes and the
//     BGPsec_Path attribute, type code 33) and the traditional AS_PATH.
//   - [ParseBGPsecPath] decodes the RFC 8205 Figures 4-7 wire grammar: the
//     length-prefixed Secure_Path sequence (pCount/Flags/AS Number segments)
//     and the Signature_Blocks (Algorithm Suite ID plus SKI and DER ECDSA
//     P-256 signatures). Mixing AS_PATH with BGPsec_Path and mismatched
//     segment/signature counts are rejected.
//   - [BuildToBeSigned] constructs the exact RFC 8205 Figure 8 per-hop signed
//     octet sequence (Target AS, the signer-to-origin Secure_Path suffix,
//     Algorithm Suite ID, AFI/SAFI and the NLRI prefix), and [Verify] checks
//     every Signature_Block hop with crypto/ecdsa against a SKI key store.
//     It also enforces pCount=0 route-server policy, Confederation flag
//     boundaries and AS-loop detection.
//   - [ParseROA] is a strict hand-rolled DER parser for
//     RouteOriginAttestation; [ROATable.Check] yields RFC 6811
//     Valid/Invalid/NotFound verdicts and blocks prefixes beyond ROA
//     maxLength and origin-AS mismatches.
//   - With Options.Strict and Options.KnownBGPSECPeers, [Verify] rejects routes
//     from known BGPsec peers whose BGPsec_Path was stripped and downgraded to
//     an unsigned AS_PATH.
//
// The package imports only the Go standard library; it has no third-party
// dependencies. The builder helpers ([BuildBGPsecUpdate],
// [BuildPlainUpdate], [EncodeROA]) produce wire-valid messages and ROA DER for
// tests, interoperability tooling and the signing side of a BGPsec speaker.
package bgpsec
