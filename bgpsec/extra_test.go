package bgpsec_test

import (
	"bytes"
	"net/netip"
	"testing"

	"formal.local/w30-06ea172fa2/bgpsec"
)

func mpUnreach(afi uint16, safi uint8, prefixes ...netip.Prefix) []byte {
	var value bytes.Buffer
	value.WriteByte(byte(afi >> 8))
	value.WriteByte(byte(afi))
	value.WriteByte(safi)
	for _, prefix := range prefixes {
		value.Write(bgpsec.EncodePrefix(prefix))
	}
	return append(attrHeader(0x80, bgpsec.AttrMPUnreachNLRI, value.Len()), value.Bytes()...)
}

func aggregatorAttr(width int, asn uint32, speaker string) []byte {
	var value []byte
	if width == 2 {
		value = []byte{byte(asn >> 8), byte(asn)}
	} else {
		value = []byte{byte(asn >> 24), byte(asn >> 16), byte(asn >> 8), byte(asn)}
	}
	speakerBytes := netip.MustParseAddr(speaker).As4()
	value = append(value, speakerBytes[:]...)
	return append(attrHeader(0xC0, bgpsec.AttrAggregator, len(value)), value...)
}

func TestMPUnreachIPv6(t *testing.T) {
	prefix := mustPrefix("2001:db8:dead::/48")
	msg := buildUpdate(nil, mpUnreach(2, 1, prefix), nil)

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	mp := update.Attributes.MPUnreach
	if mp == nil || mp.AFI != 2 || len(mp.NLRI) != 1 || mp.NLRI[0] != prefix {
		t.Fatalf("bad MP_UNREACH: %#v", mp)
	}
}

func TestMPUnreachBadAFI(t *testing.T) {
	bad := mpUnreach(99, 1)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
		t.Fatal("expected error for unsupported AFI")
	}
}

func TestMPReachBadReservedOctet(t *testing.T) {
	good := mpReachIPv6("2001:db8::1", mustPrefix("2001:db8::/32"))
	bad := append([]byte(nil), good...)
	// Locate reserved octet: 3 header + 4 MP header + 16 next hop = 23.
	bad[23] = 1
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
		t.Fatal("expected malformed MP_REACH reserved octet error")
	}
}

func TestMPReachMalformed(t *testing.T) {
	t.Run("truncated", func(t *testing.T) {
		bad := append(attrHeader(0x80, bgpsec.AttrMPReachNLRI, 2), 0, 2)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
			t.Fatal("expected malformed truncated MP_REACH")
		}
	})

	t.Run("unsupported AFI", func(t *testing.T) {
		var value bytes.Buffer
		value.WriteByte(0)
		value.WriteByte(7) // AFI 7 unsupported
		value.WriteByte(1)
		value.WriteByte(4)
		value.Write([]byte{10, 0, 0, 1})
		value.WriteByte(0)
		bad := append(attrHeader(0x80, bgpsec.AttrMPReachNLRI, value.Len()), value.Bytes()...)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
			t.Fatal("expected unsupported AFI error")
		}
	})

	t.Run("bad next hop length", func(t *testing.T) {
		var value bytes.Buffer
		value.WriteByte(0)
		value.WriteByte(1) // IPv4
		value.WriteByte(1)
		value.WriteByte(8) // illegal IPv4 next hop length
		value.Write(make([]byte, 8))
		value.WriteByte(0)
		bad := append(attrHeader(0x80, bgpsec.AttrMPReachNLRI, value.Len()), value.Bytes()...)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
			t.Fatal("expected bad next hop length error")
		}
	})
}

func TestAggregatorBadLength(t *testing.T) {
	bad := attrHeader(0xC0, bgpsec.AttrAggregator, 3)
	bad = append(bad, 0, 65, 1)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
		t.Fatal("expected malformed AGGREGATOR error")
	}
}

func TestAS4AggregatorBadLength(t *testing.T) {
	bad := attrHeader(0xC0, bgpsec.AttrAS4Aggregator, 4)
	bad = append(bad, 0, 0, 0, 100)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); err == nil {
		t.Fatal("expected malformed AS4_AGGREGATOR error")
	}
}

func TestROADeleteMissingTriePath(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.0.0.0/8", 8, 65001)); err != nil {
		t.Fatal(err)
	}
	// A disjoint prefix never creates a trie path; deletion must return false
	// without panicking and must leave the table intact.
	if engine.DeleteROA(*mustROA(t, "203.0.113.0/24", 24, 65002)) {
		t.Fatal("unexpected deletion on disjoint prefix")
	}
	if engine.Size() != 1 {
		t.Fatalf("size = %d, want 1", engine.Size())
	}
}

func TestAggregator2And4Octet(t *testing.T) {
	t.Run("4 octet", func(t *testing.T) {
		attrs := bytes.NewBuffer(aggregatorAttr(4, 4200000000, "192.0.2.5"))
		update, err := bgpsec.ParseUpdate(buildUpdate(nil, attrs.Bytes(), nil))
		if err != nil {
			t.Fatal(err)
		}
		if update.Attributes.Aggregator == nil ||
			update.Attributes.Aggregator.ASN != 4200000000 ||
			update.Attributes.Aggregator.Speaker.String() != "192.0.2.5" {
			t.Fatalf("bad aggregator: %#v", update.Attributes.Aggregator)
		}
	})

	t.Run("2 octet", func(t *testing.T) {
		attrs := bytes.NewBuffer(aggregatorAttr(2, 65000, "192.0.2.6"))
		update, err := bgpsec.ParseUpdate(buildUpdate(nil, attrs.Bytes(), nil),
			bgpsec.WithASNWidth(bgpsec.ASNWidth2))
		if err != nil {
			t.Fatal(err)
		}
		if update.Attributes.Aggregator == nil ||
			update.Attributes.Aggregator.ASN != 65000 {
			t.Fatalf("bad 2-octet aggregator: %#v", update.Attributes.Aggregator)
		}
	})
}

func TestAS4Aggregator(t *testing.T) {
	value := []byte{
		0x00, 0x00, 0x00, 0x64, // AS 100
		192, 0, 2, 9,
	}
	attr := append(attrHeader(0xC0, bgpsec.AttrAS4Aggregator, 8), value...)
	update, err := bgpsec.ParseUpdate(buildUpdate(nil, attr, nil))
	if err != nil {
		t.Fatal(err)
	}
	if update.Attributes.AS4Aggregator == nil ||
		update.Attributes.AS4Aggregator.ASN != 100 {
		t.Fatalf("bad AS4_AGGREGATOR: %#v", update.Attributes.AS4Aggregator)
	}
}

func TestRelaxedFlagChecks(t *testing.T) {
	badOptional := append(attrHeader(0x80, bgpsec.AttrOrigin, 1), 0)
	msg := buildUpdate(nil, badOptional, nil)

	// Strict mode rejects the flag mismatch.
	if _, err := bgpsec.ParseUpdate(msg); err == nil {
		t.Fatal("expected strict flag rejection")
	}
	// Relaxed mode accepts the same bytes.
	if _, err := bgpsec.ParseUpdate(msg, bgpsec.RelaxedFlagChecks()); err != nil {
		t.Fatalf("relaxed parse failed: %v", err)
	}
}

func TestPrefixEncodeRoundTrip(t *testing.T) {
	cases := []string{
		"10.0.0.0/8",
		"192.0.2.0/24",
		"172.16.5.0/30",
		"2001:db8::/32",
		"2001:db8:1234:5678::/64",
		"0.0.0.0/0",
		"::/0",
	}
	for _, cidr := range cases {
		prefix := mustPrefix(cidr)
		encoded := bgpsec.EncodePrefix(prefix)
		attrs := bytes.NewBuffer(originAttr())
		if prefix.Addr().Is4() {
			attrs.Write(asPathAttr(4, bgpsec.ASSegment{
				Type: bgpsec.ASSequence, ASNs: []uint32{65001},
			}))
			attrs.Write(nextHopAttr("10.0.0.1"))
		} else {
			attrs.Write(asPathAttr(4, bgpsec.ASSegment{
				Type: bgpsec.ASSequence, ASNs: []uint32{65001},
			}))
			attrs.Write(mpReachIPv6("2001:db8::1", prefix))
			encoded = nil
		}
		update, err := bgpsec.ParseUpdate(buildUpdate(nil, attrs.Bytes(), encoded))
		if err != nil {
			t.Fatalf("round trip %s: %v", cidr, err)
		}
		if prefix.Addr().Is4() {
			if len(update.NLRI) != 1 || update.NLRI[0] != prefix {
				t.Fatalf("round trip %s => %#v", cidr, update.NLRI)
			}
		} else {
			if update.Attributes.MPReach == nil ||
				len(update.Attributes.MPReach.NLRI) != 1 ||
				update.Attributes.MPReach.NLRI[0] != prefix {
				t.Fatalf("IPv6 round trip %s => %#v", cidr, update.Attributes.MPReach)
			}
		}
	}
}

func TestROASnapshot(t *testing.T) {
	engine := bgpsec.NewROAEngine()
	if err := engine.AddROA(mustROA(t, "10.0.0.0/8", 24, 65001)); err != nil {
		t.Fatal(err)
	}
	if err := engine.AddROA(mustROA(t, "2001:db8::/32", 48, 65002)); err != nil {
		t.Fatal(err)
	}
	snapshot := engine.Snapshot()
	if len(snapshot) != 2 {
		t.Fatalf("snapshot size = %d, want 2", len(snapshot))
	}
	// Mutating the snapshot must not affect the engine.
	snapshot[0].ASN = 999
	again := engine.Snapshot()
	for _, roa := range again {
		if roa.ASN == 999 {
			t.Fatal("snapshot aliases engine storage")
		}
	}
}
