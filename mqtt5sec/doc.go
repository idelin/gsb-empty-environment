// Package mqtt5sec is a dependency-free, offline building block for an MQTT
// 5.0 security broker host. It supplies three cooperating layers.
//
// # Binary decoding
//
// Decode parses CONNECT, AUTH, PUBLISH and SUBSCRIBE packets (and their
// property regions) straight from wire bytes. DecodeVarInt enforces the
// Variable Byte Integer rules: at most four bytes, a 28-bit value ceiling,
// no continuation bit on the fourth byte, and rejection of non-canonical
// encodings such as 0x80 0x00.
//
// # Enhanced authentication
//
// SCRAMAuthenticator and ServerSession implement SCRAM-SHA-256 (RFC 5802)
// using only the standard library, while ConnectionAuth enforces the strict
// CONNECT(AuthenticationMethod) -> AUTH(Continue) -> AUTH(Success) state
// machine. Any PUBLISH/SUBSCRIBE or other business packet observed before the
// Authenticated state returns ErrNotAuthenticated and fails the gate, so the
// host can disconnect immediately.
//
// Topic/ACL isolation
//
// MatchTopic implements level-based '+' (single level) and '#' (multi level)
// matching. A wildcard level never matches a '$'-prefixed level, so broad
// filters cannot reach '$SYS/' or '$share/' namespaces; those namespaces are
// only reachable through literal '$' filters. ACL.CoversFilter decides
// whether a requested subscription is fully contained in the caller's
// permission set, and ParseSharedSubscription validates
// '$share/{ShareName}/{filter}'.
//
// The package performs no network I/O and imports only the Go standard
// library, making it safe for air-gapped builds (GOPROXY=off).
package mqtt5sec
