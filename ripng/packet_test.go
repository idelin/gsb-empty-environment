package ripng

import (
	"net/netip"
	"testing"
)

func mustPrefix(t *testing.T, s string) netip.Prefix {
	t.Helper()
	p, err := netip.ParsePrefix(s)
	if err != nil {
		t.Fatalf("parse prefix %q: %v", s, err)
	}
	return p
}

func mustAddr(t *testing.T, s string) netip.Addr {
	t.Helper()
	a, err := netip.ParseAddr(s)
	if err != nil {
		t.Fatalf("parse addr %q: %v", s, err)
	}
	return a
}

func ll(i int) netip.Addr {
	return netip.AddrFrom16([16]byte{0xfe, 0x80, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, byte(i)})
}

func TestMarshalParseFullResponse(t *testing.T) {
	p1 := mustPrefix(t, "2001:db8:1::/64")
	p2 := mustPrefix(t, "2001:db8:2::/48")
	msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			RouteRTE(p1, 0x0102, 1),
			RouteRTE(p2, 0, 16),
		},
	}

	wire, err := msg.Marshal()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	if len(wire) != HeaderSize+2*RTESize {
		t.Fatalf("wire length = %d, want %d", len(wire), HeaderSize+2*RTESize)
	}
	if wire[0] != CommandResponse || wire[1] != ProtocolVersion || wire[2] != 0 || wire[3] != 0 {
		t.Fatalf("bad header: % x", wire[:4])
	}

	got, err := Parse(wire)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if got.Version != ProtocolVersion || got.Command != CommandResponse {
		t.Fatalf("bad header fields: %+v", got)
	}
	if len(got.Entries) != 2 {
		t.Fatalf("entries = %d, want 2", len(got.Entries))
	}
	e0 := got.Entries[0]
	if e0.Kind != KindRoute || e0.Prefix != p1 || e0.Tag != 0x0102 || e0.Metric != 1 {
		t.Fatalf("entry0 mismatch: %+v", e0)
	}
	e1 := got.Entries[1]
	if e1.Prefix != p2 || e1.Metric != Infinity {
		t.Fatalf("entry1 mismatch: %+v", e1)
	}
}

func TestNextHopRTEWireFormat(t *testing.T) {
	nh := ll(1)
	msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			NextHopRTE(nh),
			RouteRTE(mustPrefix(t, "2001:db8:9::/64"), 7, 3),
		},
	}
	wire, err := msg.Marshal()
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	// Next-Hop RTE: zero prefix length, zero tag, metric 0xFF.
	if wire[HeaderSize+16] != 0 || wire[HeaderSize+17] != 0 ||
		wire[HeaderSize+18] != 0 || wire[HeaderSize+19] != 0xFF {
		t.Fatalf("bad next-hop RTE tail: % x", wire[HeaderSize+16:HeaderSize+20])
	}
	got, err := Parse(wire)
	if err != nil {
		t.Fatalf("parse: %v", err)
	}
	if got.Entries[0].Kind != KindNextHop || got.Entries[0].NextHop != nh {
		t.Fatalf("next-hop entry mismatch: %+v", got.Entries[0])
	}
	if got.Entries[1].Kind != KindRoute {
		t.Fatalf("route entry kind mismatch: %+v", got.Entries[1])
	}
}

func TestStrictValidation(t *testing.T) {
	cases := []struct {
		name string
		msg  *Message
		want error
	}{
		{"metric zero", &Message{Command: CommandResponse, Entries: []Entry{
			RouteRTE(mustPrefix(t, "2001:db8::/32"), 0, 0)}}, ErrInvalidMetric},
		{"metric seventeen", &Message{Command: CommandResponse, Entries: []Entry{
			RouteRTE(mustPrefix(t, "2001:db8::/32"), 0, 17)}}, ErrInvalidMetric},
		{"metric sixteen ok", &Message{Command: CommandResponse, Entries: []Entry{
			RouteRTE(mustPrefix(t, "2001:db8::/32"), 0, 16)}}, nil},
		{"bad command", &Message{Command: 9, Entries: []Entry{
			RouteRTE(mustPrefix(t, "2001:db8::/32"), 0, 1)}}, ErrUnsupportedCommand},
		{"empty", &Message{Command: CommandResponse}, ErrEmptyMessage},
		{"too many", oversizedMessage(t), ErrTooManyRTEs},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			_, err := tc.msg.Marshal()
			if err != tc.want {
				t.Fatalf("err = %v, want %v", err, tc.want)
			}
		})
	}

	// Wire-level strictness.
	good, _ := (&Message{Command: CommandResponse, Entries: []Entry{
		RouteRTE(mustPrefix(t, "2001:db8::/32"), 0, 1)}}).Marshal()

	badVersion := append([]byte(nil), good...)
	badVersion[1] = 2
	if _, err := Parse(badVersion); err != ErrBadVersion {
		t.Fatalf("version err = %v, want ErrBadVersion", err)
	}

	badReserved := append([]byte(nil), good...)
	badReserved[2] = 1
	if _, err := Parse(badReserved); err != ErrReservedNotZero {
		t.Fatalf("reserved err = %v, want ErrReservedNotZero", err)
	}

	badAlign := good[:len(good)-1]
	if _, err := Parse(badAlign); err != ErrBadRTEAlignment {
		t.Fatalf("alignment err = %v, want ErrBadRTEAlignment", err)
	}

	badMetricWire := append([]byte(nil), good...)
	badMetricWire[HeaderSize+19] = 42
	if _, err := Parse(badMetricWire); err != ErrInvalidMetric {
		t.Fatalf("wire metric err = %v, want ErrInvalidMetric", err)
	}

	badPrefixLen := append([]byte(nil), good...)
	badPrefixLen[HeaderSize+16] = 129
	if _, err := Parse(badPrefixLen); err != ErrInvalidPrefixLen {
		t.Fatalf("prefix len err = %v, want ErrInvalidPrefixLen", err)
	}
}

func oversizedMessage(t *testing.T) *Message {
	t.Helper()
	entries := make([]Entry, MaxRTEs+1)
	for i := range entries {
		entries[i] = RouteRTE(mustPrefix(t, "2001:db8::/128"), 0, 1)
	}
	return &Message{Command: CommandResponse, Entries: entries}
}

func TestSplitDatagramsPreservesNextHopScope(t *testing.T) {
	nh := ll(5)
	entries := make([]Entry, 0, MaxRTEs+2)
	entries = append(entries, NextHopRTE(nh))
	for i := 0; i < MaxRTEs; i++ {
		entries = append(entries, RouteRTE(mustPrefix(t, "2001:db8::/128"), 0, 2))
	}
	// The boundary lands right after the first Next-Hop RTE is consumed.
	msgs, err := SplitDatagrams(CommandResponse, entries)
	if err != nil {
		t.Fatalf("split: %v", err)
	}
	if len(msgs) != 2 {
		t.Fatalf("datagrams = %d, want 2", len(msgs))
	}
	if len(msgs[0].Entries) != MaxRTEs {
		t.Fatalf("first datagram RTEs = %d, want %d", len(msgs[0].Entries), MaxRTEs)
	}
	first := msgs[0].Entries[0]
	if first.Kind != KindNextHop || first.NextHop != nh {
		t.Fatalf("first datagram must open with the next-hop RTE, got %+v", first)
	}
	second := msgs[1].Entries
	if second[0].Kind != KindNextHop || second[0].NextHop != nh {
		t.Fatalf("second datagram must re-open with the active next-hop RTE, got %+v", second[0])
	}
	if second[len(second)-1].Kind != KindRoute {
		t.Fatalf("last entry should be a route RTE")
	}
}

func TestResolveNextHopScopeRules(t *testing.T) {
	originator := ll(1)
	nhA := ll(2)
	nhB := ll(3)
	global := mustAddr(t, "2001:db8::1")

	msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{
			RouteRTE(mustPrefix(t, "2001:db8:a::/64"), 0, 2), // originator scope
			NextHopRTE(nhA), // switch to nhA
			RouteRTE(mustPrefix(t, "2001:db8:b::/64"), 0, 3),
			NextHopRTE(netip.IPv6Unspecified()), // explicit reset
			RouteRTE(mustPrefix(t, "2001:db8:c::/64"), 0, 4),
			NextHopRTE(global), // non-link-local: ignored
			RouteRTE(mustPrefix(t, "2001:db8:d::/64"), 0, 5),
			NextHopRTE(nhB), // switch to nhB
			RouteRTE(mustPrefix(t, "2001:db8:e::/64"), 0, 16),
		},
	}

	routes, err := msg.Resolve(originator)
	if err != nil {
		t.Fatalf("resolve: %v", err)
	}
	want := []struct {
		prefix string
		metric byte
		nh     netip.Addr
	}{
		{"2001:db8:a::/64", 2, originator},
		{"2001:db8:b::/64", 3, nhA},
		{"2001:db8:c::/64", 4, originator},
		{"2001:db8:d::/64", 5, originator}, // global next hop rejected
		{"2001:db8:e::/64", 16, nhB},
	}
	if len(routes) != len(want) {
		t.Fatalf("routes = %d, want %d", len(routes), len(want))
	}
	for i, w := range want {
		got := routes[i]
		if got.Prefix.String() != w.prefix || got.Metric != w.metric || got.NextHop != w.nh {
			t.Fatalf("route %d = %+v, want prefix=%s metric=%d nh=%s",
				i, got, w.prefix, w.metric, w.nh)
		}
	}
}

func TestResolveRejectsNonLinkLocalOriginator(t *testing.T) {
	msg := &Message{
		Command: CommandResponse,
		Entries: []Entry{RouteRTE(mustPrefix(t, "2001:db8::/64"), 0, 1)},
	}
	if _, err := msg.Resolve(mustAddr(t, "2001:db8::1")); err != ErrInvalidSource {
		t.Fatalf("err = %v, want ErrInvalidSource", err)
	}
	if _, err := msg.Resolve(mustAddr(t, "fe80::1")); err != nil {
		t.Fatalf("link-local originator should be accepted: %v", err)
	}
}
