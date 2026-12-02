// Package ripng implements an IPv6 RIP next generation (RIPng) protocol
// encoder, decoder and routing-table state machine as specified in
// RFC 2080 ("RIPng for IPv6").
//
// The package only depends on the Go standard library. Time is driven
// through an injectable Clock (see clock.go), which makes the timeout
// (180 s) and garbage-collection (120 s) state transitions fully
// deterministic and testable with a virtual clock.
package ripng

import (
	"errors"
	"net/netip"
)

// Command values carried in the first octet of a RIPng message.
const (
	CommandRequest  byte = 1
	CommandResponse byte = 2
)

// ProtocolVersion is the only RIPng version defined by RFC 2080.
const ProtocolVersion byte = 1

// HeaderSize is the fixed size, in bytes, of the RIPng message header
// (command, version and two reserved octets).
const HeaderSize = 4

// RTESize is the fixed size, in bytes, of every route table entry (RTE),
// including Next-Hop RTEs.
const RTESize = 20

// MaxRTEs bounds the number of RTEs placed in a single UDP datagram.
//
// A RIPng update is carried in a UDP/IPv6 datagram. With the minimum
// IPv6 MTU of 1280 octets, the payload available after the fixed IPv6
// (40) and UDP (8) headers is 1232 octets, which holds a 4 octet header
// plus 61 RTEs of 20 octets (4 + 61*20 = 1224). The remaining 8 octets
// are headroom for optional extension headers.
const MaxRTEs = 61

// Infinity is the RIPng metric that marks a prefix unreachable
// (RFC 2080 section 2.1.1, metric 16).
const Infinity = 16

// MinMetric and MaxMetric bound valid route-RTE metrics. The value 0xFF
// is legal only as the metric field of a Next-Hop RTE.
const (
	MinMetric = 1
	MaxMetric = Infinity
)

// EntryKind distinguishes the two wire-format interpretations of a
// 20-octet RTE.
type EntryKind int

const (
	// KindRoute is a normal prefix route RTE.
	KindRoute EntryKind = iota
	// KindNextHop is a Next-Hop RTE (metric == 0xFF).
	KindNextHop
)

// Entry is one ordered element of a RIPng message. The wire order of
// entries, including Next-Hop RTEs, is preserved so that the
// Next-Hop scoping rules can be evaluated exactly as received.
type Entry struct {
	Kind EntryKind

	// Fields of a route RTE (KindRoute).
	Prefix netip.Prefix // destination prefix
	Tag    uint16       // route tag
	Metric byte         // 1..16

	// Fields of a Next-Hop RTE (KindNextHop).
	NextHop netip.Addr // IPv6 next-hop address
}

// Message is a decoded (or about-to-be-encoded) RIPng packet.
type Message struct {
	Command byte
	Version byte
	Entries []Entry
}

// Errors returned by the encoder/decoder.
var (
	ErrEmptyMessage       = errors.New("ripng: message contains no RTEs")
	ErrTooManyRTEs        = errors.New("ripng: message exceeds 61 RTEs per datagram")
	ErrShortPacket        = errors.New("ripng: packet shorter than header")
	ErrBadRTEAlignment    = errors.New("ripng: packet length is not a whole number of 20-byte RTEs")
	ErrUnsupportedCommand = errors.New("ripng: unsupported command (must be request=1 or response=2)")
	ErrBadVersion         = errors.New("ripng: unsupported version (must be 1)")
	ErrReservedNotZero    = errors.New("ripng: header reserved octets must be zero")
	ErrInvalidMetric      = errors.New("ripng: route metric outside 1..16")
	ErrInvalidPrefix      = errors.New("ripng: route RTE carries an invalid or non-IPv6 prefix")
	ErrInvalidPrefixLen   = errors.New("ripng: route RTE prefix length exceeds 128")
	ErrInvalidNextHop     = errors.New("ripng: next-hop RTE must be IPv6 with zero tag and zero prefix length")
)

// RouteRTE builds a route RTE for prefix with the supplied route tag and
// metric. metric must be in 1..16.
func RouteRTE(prefix netip.Prefix, tag uint16, metric byte) Entry {
	return Entry{Kind: KindRoute, Prefix: prefix, Tag: tag, Metric: metric}
}

// NextHopRTE builds a Next-Hop RTE (metric 0xFF) advertising addr as the
// next hop for the route RTEs that follow it.
func NextHopRTE(addr netip.Addr) Entry {
	return Entry{Kind: KindNextHop, NextHop: addr}
}

func (e Entry) validate() error {
	switch e.Kind {
	case KindRoute:
		if e.Metric < MinMetric || e.Metric > MaxMetric {
			return ErrInvalidMetric
		}
		if !e.Prefix.IsValid() || e.Prefix.Addr().Is4() || e.Prefix.Addr().Is4In6() {
			return ErrInvalidPrefix
		}
		if e.Prefix.Bits() < 0 || e.Prefix.Bits() > 128 {
			return ErrInvalidPrefixLen
		}
		return nil
	case KindNextHop:
		addr := e.NextHop
		if !addr.IsValid() || addr.Is4() || addr.Is4In6() {
			return ErrInvalidNextHop
		}
		return nil
	default:
		return errors.New("ripng: unknown RTE kind")
	}
}

// Marshal encodes the message into one RIPng datagram. The version field
// is forced to ProtocolVersion. It returns ErrTooManyRTEs when the message
// does not fit into a single minimum-MTU datagram; use SplitDatagrams to
// fragment a large update first.
func (m *Message) Marshal() ([]byte, error) {
	if m.Command != CommandRequest && m.Command != CommandResponse {
		return nil, ErrUnsupportedCommand
	}
	if len(m.Entries) == 0 {
		return nil, ErrEmptyMessage
	}
	if len(m.Entries) > MaxRTEs {
		return nil, ErrTooManyRTEs
	}
	for i := range m.Entries {
		if err := m.Entries[i].validate(); err != nil {
			return nil, err
		}
	}

	buf := make([]byte, HeaderSize+len(m.Entries)*RTESize)
	buf[0] = m.Command
	buf[1] = ProtocolVersion
	// buf[2], buf[3] reserved, already zero.

	off := HeaderSize
	for i := range m.Entries {
		e := &m.Entries[i]
		switch e.Kind {
		case KindNextHop:
			addr := e.NextHop.As16()
			copy(buf[off:off+16], addr[:])
			// Prefix length and route tag are zero for a Next-Hop RTE.
			buf[off+19] = 0xFF
		case KindRoute:
			addr := e.Prefix.Masked().Addr().As16()
			copy(buf[off:off+16], addr[:])
			buf[off+16] = byte(e.Prefix.Bits())
			buf[off+17] = byte(e.Tag >> 8)
			buf[off+18] = byte(e.Tag)
			buf[off+19] = e.Metric
		}
		off += RTESize
	}
	return buf, nil
}

// Parse decodes one RIPng datagram. Strict header validation is applied
// (version 1, zero reserved octets) and every RTE is validated, including
// the 1..16 metric check for route RTEs and the 0xFF rule for
// Next-Hop RTEs.
func Parse(packet []byte) (*Message, error) {
	if len(packet) < HeaderSize {
		return nil, ErrShortPacket
	}
	cmd := packet[0]
	if cmd != CommandRequest && cmd != CommandResponse {
		return nil, ErrUnsupportedCommand
	}
	if packet[1] != ProtocolVersion {
		return nil, ErrBadVersion
	}
	if packet[2] != 0 || packet[3] != 0 {
		return nil, ErrReservedNotZero
	}

	body := packet[HeaderSize:]
	if len(body) == 0 {
		return nil, ErrEmptyMessage
	}
	if len(body)%RTESize != 0 {
		return nil, ErrBadRTEAlignment
	}

	msg := &Message{Command: cmd, Version: packet[1]}
	for len(body) > 0 {
		var raw [RTESize]byte
		copy(raw[:], body[:RTESize])
		body = body[RTESize:]

		var addr16 [16]byte
		copy(addr16[:], raw[:16])
		addr := netip.AddrFrom16(addr16)
		prefixLen := raw[16]
		tag := uint16(raw[17])<<8 | uint16(raw[18])
		metric := raw[19]

		if metric == 0xFF {
			// Next-Hop RTE: prefix length and route tag must be zero.
			if prefixLen != 0 || tag != 0 {
				return nil, ErrInvalidNextHop
			}
			msg.Entries = append(msg.Entries, NextHopRTE(addr.Unmap()))
			continue
		}

		if metric < MinMetric || metric > MaxMetric {
			return nil, ErrInvalidMetric
		}
		if prefixLen > 128 {
			return nil, ErrInvalidPrefixLen
		}
		prefix := netip.PrefixFrom(addr.Unmap(), int(prefixLen)).Masked()
		msg.Entries = append(msg.Entries, RouteRTE(prefix, tag, metric))
	}
	return msg, nil
}

// LearnedRoute is one resolved prefix route after applying the Next-Hop
// scoping rules to a decoded response.
type LearnedRoute struct {
	Prefix  netip.Prefix
	Tag     uint16
	Metric  byte
	NextHop netip.Addr // resolved next-hop; link-local
}

// Resolve applies the RFC 2080 Next-Hop RTE scoping rules to a decoded
// response and returns the prefix routes in wire order.
//
// The packet originator must be a link-local IPv6 address (the source
// address of the carrying UDP/IPv6 packet). A Next-Hop RTE changes the
// next hop of every following route RTE until another Next-Hop RTE is
// seen. A Next-Hop RTE carrying the unspecified address (::) restores the
// packet originator as the next hop. A non-link-local next hop is ignored
// and the scope falls back to the originator, as required by
// RFC 2080 section 2.1.2.
func (m *Message) Resolve(originator netip.Addr) ([]LearnedRoute, error) {
	if m.Command != CommandResponse {
		return nil, ErrUnsupportedCommand
	}
	if !isLinkLocalUnicast(originator) {
		return nil, ErrInvalidSource
	}

	out := make([]LearnedRoute, 0, len(m.Entries))
	current := originator
	for i := range m.Entries {
		e := &m.Entries[i]
		switch e.Kind {
		case KindNextHop:
			nh := e.NextHop
			switch {
			case nh.IsUnspecified():
				// Explicit scope reset: use the packet originator.
				current = originator
			case isLinkLocalUnicast(nh):
				current = nh
			default:
				// Non-link-local next hops are never accepted;
				// fall back to the originator without raising an error,
				// because the rest of the message may still be valid.
				current = originator
			}
		case KindRoute:
			out = append(out, LearnedRoute{
				Prefix:  e.Prefix,
				Tag:     e.Tag,
				Metric:  e.Metric,
				NextHop: current,
			})
		}
	}
	return out, nil
}

// SplitDatagrams splits a (possibly oversized) ordered list of entries
// into messages that each carry at most MaxRTEs entries. Next-Hop scoping
// is preserved across fragments: when a fragment boundary falls between
// a Next-Hop RTE and the route RTEs that depend on it, the active
// Next-Hop RTE is re-emitted at the start of the following fragment.
// The all-zeros reset RTE (::) is never re-emitted, because originator
// scope is the implicit default of every datagram.
func SplitDatagrams(command byte, entries []Entry) ([]*Message, error) {
	if len(entries) == 0 {
		return nil, ErrEmptyMessage
	}
	for i := range entries {
		if err := entries[i].validate(); err != nil {
			return nil, err
		}
	}

	var msgs []*Message
	current := make([]Entry, 0, MaxRTEs)
	var activeNH *Entry // last meaningful Next-Hop RTE, nil = originator scope

	flush := func() {
		if len(current) == 0 {
			return
		}
		msgs = append(msgs, &Message{Command: command, Entries: current})
		current = make([]Entry, 0, MaxRTEs)
	}

	for i := range entries {
		e := entries[i]
		if e.Kind == KindNextHop {
			// Track scope. The reset RTE (::) clears the remembered scope.
			if e.NextHop.IsUnspecified() {
				activeNH = nil
			} else {
				nh := e
				activeNH = &nh
			}
		}

		if len(current) >= MaxRTEs {
			flush()
			// Re-establish next-hop scope in the new datagram.
			if activeNH != nil && e.Kind != KindNextHop {
				current = append(current, *activeNH)
			}
		}
		current = append(current, e)
	}
	flush()
	return msgs, nil
}

// IsUnreachable reports whether metric denotes an unreachable prefix.
func IsUnreachable(metric byte) bool {
	return metric >= Infinity
}
