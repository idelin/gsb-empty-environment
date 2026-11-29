// Package bmp implements a zero-dependency RFC 7854 / RFC 8671 BGP
// Monitoring Protocol (BMP) version 3 codec and multi-view route state
// machine.
//
// # Codec
//
// Decode parses one complete BMP v3 message and rejects unsupported protocol
// versions, malformed length fields, truncated TLVs and invalid flag
// combinations. Message.Encode reverses the process. NewReader frames a live
// TCP byte stream into individual messages.
//
// All BMP message types are covered: common header, per-peer header with the
// V/L/A/F/O flag octet, Initiation, Termination, Peer Up, Peer Down, Route
// Monitoring and Statistics Reports, including a self-contained decoder for
// the embedded BGP OPEN and UPDATE messages.
//
// # State machine
//
// Monitor enforces the session lifecycle: Initiation must precede peer
// traffic, Route Monitoring is rejected before Peer Up, and Peer Down
// atomically clears every view and End-of-RIB marker of the affected peer so
// no ghost route remains. Routes are isolated by
// (PeerDistinguisher, PeerAddress, PeerAS, ViewType), so a Post-Policy
// withdraw can never modify the Pre-Policy Adj-RIB-In.
//
// The four RFC 7854/8671 views are Pre-Policy Adj-RIB-In, Post-Policy
// Adj-RIB-In, Loc-RIB and Adj-RIB-Out. DiffPrePost computes the real-time
// policy difference set (rejected prefixes and changed LOCAL_PREF, MED or
// COMMUNITY), while statistics counters track monotonic deltas and gauge
// samples separately.
package bmp
