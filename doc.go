// Package federation implements offline OpenID Federation 1.0 entity
// statement parsing, trust chain discovery, cryptographic key binding,
// metadata policy merging, and leaf metadata validation.
//
// Trust Anchors must be supplied as locally pinned JWKS values. Entity
// Configurations and Subordinate Statements are parsed from compact JWTs and
// must use the "entity-statement+jwt" type. A resolved TrustChain is ordered
// from the Trust Anchor to the leaf and contains the effective metadata policy
// plus the policy-checked leaf metadata.
//
// The package supports RSA (RS* and PS*), ECDSA (ES*), and Ed25519 (EdDSA)
// signatures using only the Go standard library.
package federation
