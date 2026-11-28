// Package paseto is a zero-dependency, specification-faithful implementation
// of PASETO v4 and PASERK v4 key identifiers.
//
// It provides the two PASETO v4 purposes:
//
//   - v4.public: Ed25519 public-key signatures over
//     PAE("v4.public.", message, footer, implicit_assertion).
//   - v4.local: authenticated encryption using XChaCha20 for confidentiality
//     and a keyed BLAKE2b-256 tag over the PAE-authenticated associated data.
//
// Security properties enforced by this package:
//
//   - Every signature/tag input is built with the length-prefixed PAE
//     function, eliminating boundary-concatenation collisions.
//   - Tokens use strict unpadded base64url: padding, whitespace, alphabet
//     violations and non-canonical trailing bits are all rejected.
//   - Only the "v4" version and the "public"/"local" purposes are accepted,
//     blocking version or purpose downgrade tokens.
//   - v4.local authentication tags are compared in constant time before any
//     decryption occurs, so malformed tags never expose a ciphertext oracle.
//   - The footer and the never-serialized implicit assertion are both bound
//     cryptographically, preventing footer injection and cross-environment
//     replay.
//   - PASERK k4.lid/k4.pid identifiers may be bound to a footer "kid", and
//     JSON payloads/footers are depth- and size-limited against parser DoS.
//
// All cryptographic primitives (BLAKE2b per RFC 7693, ChaCha20 per RFC 8439
// and XChaCha20 per draft-irtf-cfrg-xchacha) are implemented in this package
// on top of the Go standard library; there are no external dependencies.
package paseto
