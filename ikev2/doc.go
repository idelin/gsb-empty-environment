// Package ikev2 implements a memory-safe, dependency-free IKEv2 (RFC 7296)
// parser and negotiation state machine for cross-cloud IPsec VPN edge
// gateways.
//
// The package is built exclusively on the Go standard library and is designed
// to be called directly by a gateway IKE negotiation engine:
//
//   - ParseMessage / ParseHeader / ParsePayloadChain implement the 28-byte
//     IKE header and the generic payload chain (RFC 7296 3.1/3.2), with
//     strict length accounting, trailing-byte detection and rejection of
//     critical unknown payloads.
//   - StatelessCookie implements the COOKIE Notify (type 16390)
//     anti-reflection/amplification mechanism using rotating HMAC-SHA256
//     keys bound to the initiator SPI, source address and nonce.
//   - ParseSA and Policy decode proposal/transform substructures and enforce
//     a cryptographic baseline that blocks weak ciphers, integrity
//     algorithms, DH groups and truncation-based downgrade attempts.
//   - ReplayWindow / ReplayPair implement RFC 7296 section 2.3 sliding-window
//     Message ID anti-replay in both directions.
//   - Engine wires the pieces together and tracks the IKE_SA_INIT ->
//     IKE_AUTH -> established state progression.
package ikev2
