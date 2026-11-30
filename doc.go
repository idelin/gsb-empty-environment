// Package openpgp implements a strict, byte-level OpenPGP packet decoder and
// offline signature verifier for v4 Ed25519 certificates and signatures.
//
// Security metadata is accepted only from the cryptographically authenticated
// hashed subpacket area. The package supports RFC 4880 packet and v4 key
// structures plus the RFC 9580 native Ed25519 signature encoding. It has no
// third-party dependencies.
package openpgp
