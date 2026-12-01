// Package openpgp is a deliberately small, standard-library-only OpenPGP
// packet parser and verifier for security gateways and artifact-signing
// services.
//
// Security model:
//
//   - Packet bodies are fully buffered under hard packet, message, packet-count,
//     compression-depth, and decompression-size limits.
//   - The obsolete Tag 9 Symmetrically Encrypted Data packet is rejected by
//     default and is never decrypted by this package.
//   - SEIPD is restricted to version 1. Decryption returns data only after the
//     trailing 22-octet MDC packet and its SHA-1 digest have been verified in
//     constant time.
//   - Signature creation/expiration, key expiration, key flags, issuer
//     fingerprint, revocation reason, primary-user-ID, and embedded-signature
//     values are parsed only from the hashed subpacket area. The presence of
//     any of these in the unhashed area makes TrustValid and all binding
//     verification fail.
//   - A signing-capable subkey is accepted only when its binding signature
//     contains a valid embedded primary-key binding signature (signature type
//     0x19), verified against the subkey over the primary-key and subkey
//     framing.
//
// ParsePackets, ParseSignature, ParsePublicKey, ValidateSubkeyBinding,
// DecryptSEIPD, and ParseKeyring are the primary entry points. The package has
// no dependencies outside the Go standard library.
package openpgp
