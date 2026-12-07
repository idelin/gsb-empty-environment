// Package amt implements a standards-oriented, security-focused subset of
// Automatic Multicast Tunneling (RFC 7450).
//
// It provides strict binary parsing and construction for all seven AMT
// message types, boundary validation for encapsulated IGMPv3/MLDv2 reports,
// dual-generation HMAC-SHA-256 Response MAC verification, and a relay-side
// handshake/session guard. The package depends only on the Go standard
// library.
package amt
