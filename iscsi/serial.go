// Package iscsi implements the server (target) side session scheduling core
// of RFC 7143 (iSCSI): the session-wide CmdSN sliding window with
// out-of-order resequencing across multiple connections per session (MC/S),
// Immediate command bypass, per-connection StatSN/ExpStatSN acknowledgement
// with SNACK retransmission buffering, and ERL2 allegiance reassignment of
// in-flight tasks after connection failure.
//
// The package has no external dependencies.
package iscsi

// Serial number arithmetic per RFC 1982. 32-bit sequence numbers wrap
// around; two sequence numbers are comparable as long as their difference
// is less than 2^31.
//
// The comparisons are implemented with a single subtraction reinterpreted
// as a signed value, which is exactly the RFC 1982 recommendation and is
// immune to wrap-around (e.g. 0xFFFFFFFE correctly precedes 1).

// SerialLess reports whether a precedes b in RFC 1982 serial space.
func SerialLess(a, b uint32) bool { return int32(a-b) < 0 }

// SerialLessEqual reports whether a precedes or equals b.
func SerialLessEqual(a, b uint32) bool { return int32(a-b) <= 0 }

// SerialGreater reports whether a follows b in RFC 1982 serial space.
func SerialGreater(a, b uint32) bool { return int32(a-b) > 0 }

// SerialGreaterEqual reports whether a follows or equals b.
func SerialGreaterEqual(a, b uint32) bool { return int32(a-b) >= 0 }
