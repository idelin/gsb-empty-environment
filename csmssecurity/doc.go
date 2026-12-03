// Package csmssecurity provides security primitives for an OCPP 2.0.1
// charging station management system (CSMS) gateway.
//
// The package deliberately depends only on the Go standard library. It
// addresses three security boundaries:
//
//   - Transport negotiation for OCPP Security Profile 2 and 3. A negotiation
//     fails closed when TLS, the OCPP 2.0.1 WebSocket subprotocol, client
//     certificate trust, or Basic credentials do not satisfy the configured
//     minimum profile.
//   - Device certificate issuance and rotation. A certificate authority issues
//     device certificates from a signed CSR, and a state machine rejects
//     lifecycle transitions that could silently replace or reactivate a
//     credential.
//   - Offline charging records. Each record is signed with Ed25519 and linked
//     to the previous record by its SHA-256 digest. A replay store advances
//     only after an entire batch has passed signature, sequence, and chain
//     checks.
package csmssecurity
