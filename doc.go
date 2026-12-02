// Package edhoc implements a dependency-free RFC 9528 EDHOC state machine for
// constrained IoT onboarding.
//
// The package enforces deterministic CBOR decoding (shortest integer/length
// encodings, no indefinite lengths, canonical map key ordering, no duplicate
// keys, and no trailing data), authenticated suite negotiation with anti-
// downgrade checks, transcript hashing, ID_CRED-to-CRED binding, and critical
// EAD processing. All cryptographic primitives are from the Go standard library;
// AES-CCM is provided internally with the RFC 9528 parameters.
//
// # Message layout
//
// message_1 is a CBOR sequence (METHOD, SUITES_I, G_X, C_I, EAD_1). The final
// RFC 9528 message_2 is one byte string containing G_Y || CIPHERTEXT_2, and
// C_R is encrypted inside PLAINTEXT_2. message_3 and message_4 are one byte
// string each.
//
// In the final RFC 9528 transcript definition TH_2 = H(G_Y, H(message_1)).
// Because C_R is encrypted in message_2, C_R is bound through context_2 and
// TH_3 rather than TH_2. H(message_1) covers the complete original CBOR
// sequence, including every element of SUITES_I.
//
// # State machines
//
// Initiator: Message1 -> HandleError (optional negotiation retry) ->
// HandleMessage2 -> HandleMessage4. Responder: HandleMessage1 ->
// HandleMessage3. Each instance is single-use; out-of-order and replayed
// messages are rejected by the state machine.
//
// A wrong selected cipher suite is reported as a normal RFC 9528 Error Message
// carrying SUITES_R. The Initiator accepts a retry suite only when it was in
// the original SUITES_I offer and is enabled by SuitePolicy.
package edhoc
