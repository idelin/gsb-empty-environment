// Package dnstcp implements an RFC 7766 / RFC 7828 DNS-over-TCP transport
// state machine using only the Go standard library.
//
// # RFC 7766 transport
//
// DNS messages on TCP are framed by a 2-octet big-endian length prefix
// followed by the message. FrameReader reassembles frames from an arbitrary
// byte stream, transparently handling half packets and sticky/coalesced
// packets via io.ReadFull. Frames declaring fewer than 12 octets (the fixed
// DNS header) are rejected with ErrShortMessage, and messages above the
// 65535-octet wire limit are rejected with ErrMessageTooLarge.
//
// # Pipelining and multiplexing
//
// Client pipelines many concurrent queries over one long-lived connection.
// Every in-flight request occupies a slot keyed by the (QueryID, QNAME,
// QTYPE) triple rather than the 16-bit ID alone, so ID reuse cannot cause a
// reordered response to be delivered to the wrong caller. Collisions on an
// occupied key are either rejected (CollisionReject) or queued until the
// slot is released (CollisionQueue). Per-request timeouts remove only their
// own slot. Responses arriving out of order are matched back to the exact
// originating Exchange call.
//
// # RFC 7828 keepalive
//
// FindKeepalive parses the edns-tcp-keepalive option (option code 11) from
// an OPT RR. A server-supplied timeout renegotiates the client's idle close
// timer; a bare option (no value) leaves the current timer in place.
// KeepaliveOPT and KeepaliveOptionData build the corresponding wire data.
//
// # Graceful shutdown
//
// Shutdown performs a FIN half-close (CloseWrite when supported), then
// waits up to Config.DrainTimeout for in-flight requests to drain before
// fully closing the connection. Close forces immediate teardown and fails
// every outstanding request.
package dnstcp
