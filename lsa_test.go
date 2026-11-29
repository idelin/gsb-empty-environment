package ospfv3

import (
	"bytes"
	"encoding/binary"
	"errors"
	"net/netip"
	"testing"
)

func TestCompareSequenceBoundaries(t *testing.T) {
	tests := []struct {
		name string
		a, b uint32
		want int
	}{
		{"initial before next", 0x80000001, 0x80000002, -1},
		{"next after initial", 0x80000002, 0x80000001, 1},
		{"max positive after initial", 0x7FFFFFFF, 0x80000001, 1},
		{"initial before max positive", 0x80000001, 0x7FFFFFFF, -1},
		{"minus one after initial", 0xFFFFFFFF, 0x80000001, 1},
		{"minus one before max positive", 0xFFFFFFFF, 0x7FFFFFFF, -1},
		{"reserved below initial", 0x80000000, 0x80000001, -1},
		{"zero after initial", 0, 0x80000001, 1},
		{"equal", 0x12345678, 0x12345678, 0},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			got := CompareSequence(tt.a, tt.b)
			switch {
			case tt.want < 0 && got >= 0, tt.want > 0 && got <= 0, tt.want == 0 && got != 0:
				t.Fatalf("CompareSequence(0x%08x, 0x%08x) = %d, want sign %d", tt.a, tt.b, got, tt.want)
			}
			if reverse := CompareSequence(tt.b, tt.a); reverse != -got {
				t.Fatalf("CompareSequence is not antisymmetric: %d vs %d", got, reverse)
			}
		})
	}
}

func TestSequenceValidity(t *testing.T) {
	if IsValidSequence(ReservedSequenceNumber) {
		t.Fatal("0x80000000 must be invalid")
	}
	for _, seq := range []uint32{0, InitialSequenceNumber, MaxSequenceNumber, 0xFFFFFFFF} {
		if !IsValidSequence(seq) {
			t.Fatalf("0x%08x should be valid", seq)
		}
	}
}

func TestCompareLSARecency(t *testing.T) {
	base := &LSA{Header: Header{SequenceNumber: 0x80000010, Checksum: 0x1234, Age: 100}}

	t.Run("sequence dominates checksum and age", func(t *testing.T) {
		newer := &LSA{Header: Header{SequenceNumber: 0x80000011, Checksum: 0x0001, Age: 3599}}
		if CompareLSA(newer, base) <= 0 {
			t.Fatal("higher sequence number must be more recent")
		}
		if CompareLSA(base, newer) >= 0 {
			t.Fatal("reverse comparison is wrong")
		}
	})

	t.Run("checksum breaks sequence tie", func(t *testing.T) {
		higher := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: 0x1235, Age: 3599}}
		if CompareLSA(higher, base) <= 0 {
			t.Fatal("higher checksum must be more recent")
		}
		lower := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: 0x1233, Age: 0}}
		if CompareLSA(lower, base) >= 0 {
			t.Fatal("lower checksum must be older")
		}
	})

	t.Run("age difference boundaries", func(t *testing.T) {
		within := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: base.Checksum, Age: base.Age + MaxAgeDiff}}
		if CompareLSA(within, base) != 0 {
			t.Fatalf("age difference of exactly MaxAgeDiff must compare equal: %d", CompareLSA(within, base))
		}
		beyond := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: base.Checksum, Age: base.Age + MaxAgeDiff + 1}}
		if CompareLSA(base, beyond) <= 0 {
			t.Fatal("younger instance must win when ages differ by more than MaxAgeDiff")
		}
		if CompareLSA(beyond, base) >= 0 {
			t.Fatal("older instance must lose when ages differ by more than MaxAgeDiff")
		}
	})

	t.Run("max age wins", func(t *testing.T) {
		maxAge := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: base.Checksum, Age: MaxAge}}
		if CompareLSA(maxAge, base) <= 0 {
			t.Fatal("MaxAge must be more recent than non-MaxAge")
		}
		if CompareLSA(base, maxAge) >= 0 {
			t.Fatal("non-MaxAge must be older than MaxAge")
		}
		otherMax := &LSA{Header: Header{SequenceNumber: base.SequenceNumber, Checksum: base.Checksum, Age: MaxAge}}
		if CompareLSA(maxAge, otherMax) != 0 {
			t.Fatal("two MaxAge instances must compare equal")
		}
	})
}

func fletcherResidues(raw []byte) (uint16, uint16) {
	var c0, c1 uint32
	for i := 2; i < len(raw); i++ {
		c0 = (c0 + uint32(raw[i])) % 255
		c1 = (c1 + c0) % 255
	}
	return uint16(c0), uint16(c1)
}

func TestFletcherChecksumRoundTrip(t *testing.T) {
	l := makeRouter(t, rid1, InitialSequenceNumber,
		P2PLink(10, 1, 2, rid2),
		TransitLink(20, 3, 100, rid3),
	)
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if !VerifyFletcherChecksum(raw) {
		t.Fatal("VerifyFletcherChecksum rejected a freshly marshaled LSA")
	}
	if !l.ChecksumValid() {
		t.Fatal("ChecksumValid rejected a freshly marshaled LSA")
	}
	c0, c1 := fletcherResidues(raw)
	if c0 != 0 || c1 != 0 {
		t.Fatalf("independent Fletcher residues = (%d,%d), want (0,0)", c0, c1)
	}

	l.Age = 1234
	if !l.ChecksumValid() {
		t.Fatal("LS Age must not participate in the checksum")
	}

	tampered := append([]byte(nil), raw...)
	tampered[len(tampered)-1] ^= 0xFF
	if VerifyFletcherChecksum(tampered) {
		t.Fatal("tampered LSA still verified")
	}

	extra := append(append([]byte(nil), raw...), 0xDE, 0xAD)
	if !VerifyFletcherChecksum(extra) {
		t.Fatal("trailing bytes must be excluded using the Length field")
	}
}

func TestParseRouterLSA(t *testing.T) {
	body := &RouterLSA{
		Flags:   RouterFlagV | RouterFlagB,
		Options: 0xABCDEF,
		Links: []RouterLink{
			P2PLink(10, 1, 2, rid2),
			TransitLink(20, 3, 100, rid3),
		},
	}
	l, err := NewRouterLSA(rid1, InitialSequenceNumber, body)
	if err != nil {
		t.Fatal(err)
	}
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) != 20+6+2*16 {
		t.Fatalf("raw length = %d", len(raw))
	}
	parsed, err := ParseLSA(raw)
	if err != nil {
		t.Fatal(err)
	}
	if parsed.Type != LSATypeRouter || parsed.LinkStateID != 0 ||
		parsed.AdvertisingRouter != rid1 || parsed.SequenceNumber != InitialSequenceNumber {
		t.Fatalf("parsed header = %+v", parsed.Header)
	}
	got, err := parsed.RouterBody()
	if err != nil {
		t.Fatal(err)
	}
	if got.Flags != body.Flags || got.Options != body.Options || len(got.Links) != len(body.Links) {
		t.Fatalf("parsed body = %+v, want %+v", got, body)
	}
	for i := range got.Links {
		if got.Links[i] != body.Links[i] {
			t.Fatalf("link %d = %+v, want %+v", i, got.Links[i], body.Links[i])
		}
	}
}

func TestParseNetworkLSA(t *testing.T) {
	l := makeNetwork(t, rid2, 100, InitialSequenceNumber, rid1, rid2, rid3)
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	if len(raw) != 20+6+3*4 {
		t.Fatalf("raw length = %d", len(raw))
	}
	parsed, err := ParseLSA(raw)
	if err != nil {
		t.Fatal(err)
	}
	body, err := parsed.NetworkBody()
	if err != nil {
		t.Fatal(err)
	}
	want := []RouterID{rid1, rid2, rid3}
	for i := range want {
		if body.AttachedRouters[i] != want[i] {
			t.Fatalf("attached router %d = %s, want %s", i, body.AttachedRouters[i], want[i])
		}
	}
}

func TestParseIntraAreaPrefixLSA(t *testing.T) {
	prefixes := []Prefix{
		mustPrefix(t, "::/0", 0, 0),
		mustPrefix(t, "2001:db8::/32", PrefixOptionP, 10),
		mustPrefix(t, "2001:db8:1::/64", PrefixOptionLA, 0),
		mustPrefix(t, "2001:db8:1::1/128", PrefixOptionNU, 20),
		mustPrefix(t, "2001:db8:2::/48", 0, 30),
		mustPrefix(t, "2001:db8:3::/80", 0, 40),
	}
	l := makePrefixes(t, rid2, InitialSequenceNumber, LSATypeRouter, 0, rid2, prefixes...)
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseLSA(raw)
	if err != nil {
		t.Fatal(err)
	}
	body, err := parsed.IntraAreaPrefixBody()
	if err != nil {
		t.Fatal(err)
	}
	if body.ReferenceType != LSATypeRouter || body.ReferenceLinkStateID != 0 ||
		body.ReferenceRouter != rid2 {
		t.Fatalf("bad reference: %+v", body)
	}
	if len(body.Prefixes) != len(prefixes) {
		t.Fatalf("got %d prefixes, want %d", len(body.Prefixes), len(prefixes))
	}
	for i := range prefixes {
		if body.Prefixes[i] != prefixes[i] {
			t.Fatalf("prefix %d = %+v, want %+v", i, body.Prefixes[i], prefixes[i])
		}
	}
}

func TestPrefixMarshalMasksHostBits(t *testing.T) {
	l := makePrefixes(t, rid1, InitialSequenceNumber, LSATypeRouter, 0, rid1,
		Prefix{Prefix: netip.MustParsePrefix("2001:db8::1/64"), Metric: 5})
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseLSA(raw)
	if err != nil {
		t.Fatal(err)
	}
	body, err := parsed.IntraAreaPrefixBody()
	if err != nil {
		t.Fatal(err)
	}
	if body.Prefixes[0].Prefix.String() != "2001:db8::/64" {
		t.Fatalf("prefix not masked: %s", body.Prefixes[0].Prefix)
	}
}

func TestPrefixValidation(t *testing.T) {
	if err := (Prefix{Prefix: netip.MustParsePrefix("192.0.2.0/24")}).Validate(); !errors.Is(err, ErrInvalidPrefix) {
		t.Fatalf("IPv4 prefix validation error = %v", err)
	}
	if err := (Prefix{}).Validate(); !errors.Is(err, ErrInvalidPrefix) {
		t.Fatalf("invalid prefix validation error = %v", err)
	}
}

func TestPrefixOptionBitValues(t *testing.T) {
	if PrefixOptionNU != 0x01 || PrefixOptionLA != 0x02 || PrefixOptionP != 0x08 {
		t.Fatalf("PrefixOptions bits = NU:%#x LA:%#x P:%#x, want 0x01/0x02/0x08",
			PrefixOptionNU, PrefixOptionLA, PrefixOptionP)
	}
	if got := PrefixOptionString(PrefixOptionNU | PrefixOptionLA | PrefixOptionP); got != "NU,LA,P" {
		t.Fatalf("PrefixOptionString = %q", got)
	}
}

func TestReservedSequenceRejected(t *testing.T) {
	_, err := NewRouterLSA(rid1, ReservedSequenceNumber, &RouterLSA{})
	if !errors.Is(err, ErrReservedSequence) {
		t.Fatalf("error = %v, want ErrReservedSequence", err)
	}
	l := makeRouter(t, rid1, InitialSequenceNumber)
	l.SequenceNumber = ReservedSequenceNumber
	if err := l.Validate(); !errors.Is(err, ErrReservedSequence) {
		t.Fatalf("Validate error = %v, want ErrReservedSequence", err)
	}
}

func TestRouterLSAFragmentLinkStateIDs(t *testing.T) {
	fragment0, err := NewRouterLSAFragment(rid1, 0, InitialSequenceNumber, &RouterLSA{})
	if err != nil {
		t.Fatal(err)
	}
	fragment7, err := NewRouterLSAFragment(rid1, 7, InitialSequenceNumber, &RouterLSA{})
	if err != nil {
		t.Fatal(err)
	}
	if fragment0.LinkStateID == fragment7.LinkStateID {
		t.Fatal("Router-LSA fragments must have distinct Link State IDs")
	}
	if fragment0.AdvertisingRouter != fragment7.AdvertisingRouter {
		t.Fatal("Router-LSA fragments must share the Advertising Router")
	}
}

func TestParseTruncatedAndBadLength(t *testing.T) {
	if _, err := ParseLSA(make([]byte, 19)); !errors.Is(err, ErrMalformedLSA) {
		t.Fatalf("short buffer error = %v", err)
	}
	raw := make([]byte, 20)
	binary.BigEndian.PutUint16(raw[2:4], LSATypeRouter)
	binary.BigEndian.PutUint16(raw[18:20], 19)
	if _, err := ParseLSA(raw); !errors.Is(err, ErrInvalidLength) {
		t.Fatalf("bad length error = %v", err)
	}
	binary.BigEndian.PutUint16(raw[18:20], 21)
	if _, err := ParseLSA(raw); !errors.Is(err, ErrInvalidLength) {
		t.Fatalf("length beyond buffer error = %v", err)
	}
}

func TestParseLSAHeaderWithoutBody(t *testing.T) {
	l := makeRouter(t, rid1, InitialSequenceNumber, P2PLink(1, 1, 2, rid2))
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	h, err := ParseLSAHeader(raw[:20])
	if err != nil {
		t.Fatal(err)
	}
	if h.Type != LSATypeRouter || h.LinkStateID != 0 || h.AdvertisingRouter != rid1 ||
		h.Length != uint16(len(raw)) || h.SequenceNumber != InitialSequenceNumber {
		t.Fatalf("header = %+v", h)
	}
}

func TestParseIgnoresTrailingBytes(t *testing.T) {
	l := makeRouter(t, rid1, InitialSequenceNumber, P2PLink(1, 1, 2, rid2))
	raw, err := l.Marshal()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseLSA(append(append([]byte(nil), raw...), 1, 2, 3, 4))
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(parsed.Body, l.Body) {
		t.Fatal("body differs")
	}
}

func TestWireLayoutOffsets(t *testing.T) {
	t.Run("router body", func(t *testing.T) {
		l := makeRouter(t, rid1, InitialSequenceNumber,
			P2PLink(0x1234, 0x01020304, 0x05060708, rid2))
		raw, err := l.Marshal()
		if err != nil {
			t.Fatal(err)
		}
		body := raw[20:]
		if body[0] != 0 || body[1] != 0 || body[2] != 0 || body[3] != 0 {
			t.Fatalf("router flags/options = % x", body[:4])
		}
		if got := binary.BigEndian.Uint16(body[4:6]); got != 1 {
			t.Fatalf("link count = %d", got)
		}
		link := body[6:]
		if link[0] != byte(LinkTypePointToPoint) || link[1] != 0 {
			t.Fatalf("link type/pad = % x", link[:2])
		}
		if got := binary.BigEndian.Uint16(link[2:4]); got != 0x1234 {
			t.Fatalf("metric = %#x", got)
		}
		if got := binary.BigEndian.Uint32(link[4:8]); got != 0x01020304 {
			t.Fatalf("interface ID = %#x", got)
		}
		if got := binary.BigEndian.Uint32(link[8:12]); got != 0x05060708 {
			t.Fatalf("neighbor interface ID = %#x", got)
		}
		if got := binary.BigEndian.Uint32(link[12:16]); got != uint32(rid2) {
			t.Fatalf("neighbor router ID = %#x", got)
		}
	})

	t.Run("network body", func(t *testing.T) {
		l := makeNetwork(t, rid2, 100, InitialSequenceNumber, rid1, rid2)
		raw, err := l.Marshal()
		if err != nil {
			t.Fatal(err)
		}
		body := raw[20:]
		if body[0] != 0 {
			t.Fatalf("reserved byte = %#x", body[0])
		}
		if got := binary.BigEndian.Uint16(body[4:6]); got != 2 {
			t.Fatalf("attached count = %d", got)
		}
		if got := binary.BigEndian.Uint32(body[6:10]); got != uint32(rid1) {
			t.Fatalf("first attached = %#x", got)
		}
	})

	t.Run("intra-area prefix body", func(t *testing.T) {
		l := makePrefixes(t, rid2, InitialSequenceNumber, LSATypeRouter, 0, rid2,
			mustPrefix(t, "2001:db8::/32", PrefixOptionLA, 7))
		raw, err := l.Marshal()
		if err != nil {
			t.Fatal(err)
		}
		body := raw[20:]
		if got := binary.BigEndian.Uint16(body[0:2]); got != 1 {
			t.Fatalf("prefix count = %d", got)
		}
		if got := binary.BigEndian.Uint16(body[2:4]); got != LSATypeRouter {
			t.Fatalf("reference type = %#x", got)
		}
		if got := binary.BigEndian.Uint32(body[4:8]); got != 0 {
			t.Fatalf("reference LSID = %#x", got)
		}
		if got := binary.BigEndian.Uint32(body[8:12]); got != uint32(rid2) {
			t.Fatalf("reference advertising router = %#x", got)
		}
		prefix := body[12:]
		if prefix[0] != 32 || prefix[1] != PrefixOptionLA {
			t.Fatalf("prefix length/options = % x", prefix[:2])
		}
		if got := binary.BigEndian.Uint16(prefix[2:4]); got != 7 {
			t.Fatalf("prefix metric = %d", got)
		}
		if !bytes.Equal(prefix[4:8], []byte{0x20, 0x01, 0x0d, 0xb8}) {
			t.Fatalf("prefix bytes = % x", prefix[4:8])
		}
	})

	t.Run("lsa header", func(t *testing.T) {
		l := makeRouter(t, rid1, InitialSequenceNumber)
		l.Age = 123
		raw, err := l.Marshal()
		if err != nil {
			t.Fatal(err)
		}
		if got := binary.BigEndian.Uint16(raw[0:2]); got != 123 {
			t.Fatalf("age = %d", got)
		}
		if got := binary.BigEndian.Uint16(raw[2:4]); got != LSATypeRouter {
			t.Fatalf("type = %#x", got)
		}
		if got := binary.BigEndian.Uint32(raw[4:8]); got != 0 {
			t.Fatalf("link state ID = %#x", got)
		}
		if got := binary.BigEndian.Uint32(raw[8:12]); got != uint32(rid1) {
			t.Fatalf("advertising router = %#x", got)
		}
		if got := binary.BigEndian.Uint32(raw[12:16]); got != InitialSequenceNumber {
			t.Fatalf("sequence = %#x", got)
		}
		if got := binary.BigEndian.Uint16(raw[18:20]); got != uint16(len(raw)) {
			t.Fatalf("length = %d", got)
		}
	})
}
