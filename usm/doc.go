// Package usm implements an importable, standard-library-only SNMPv3 User-Based
// Security Model (RFC 3414) with the HMAC-SHA-256 authentication profile and
// RFC 7860-compatible SHA-256 password-to-localized-key derivation.
//
// It provides BER security-parameter and minimal SNMPv3 message codecs,
// zero-filled HMAC digest signing/verification, AES-128-CFB and CBC-DES
// privacy transforms, authoritative and non-authoritative 150-second time
// window state, the MaxEngineBoots latch, unknown-EngineID discovery and a
// replay cache. The package does not perform network I/O; callers transport
// the encoded wire messages between Agent and DiscoveryClient.
package usm
