package bgpsec_test

import (
	"bytes"
	"errors"
	"testing"

	"formal.local/w30-06ea172fa2/bgpsec"
)

func TestParseValidIPv4Update(t *testing.T) {
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{64500, 64501, 64502},
	}))
	attrs.Write(nextHopAttr("10.0.0.1"))
	attrs.Write(localPrefAttr())
	attrs.Write(communitiesAttr(0x00010064))

	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(update.NLRI) != 1 || update.NLRI[0] != mustPrefix("192.0.2.0/24") {
		t.Fatalf("bad NLRI: %#v", update.NLRI)
	}
	if update.Attributes.NextHop.String() != "10.0.0.1" {
		t.Fatalf("bad next hop: %s", update.Attributes.NextHop)
	}
	if update.ASNWidth != bgpsec.ASNWidth4 {
		t.Fatalf("expected 4-octet width, got %d", update.ASNWidth)
	}
	if !update.HasOriginAS || update.OriginAS != 64502 {
		t.Fatalf("bad origin AS: %d (present=%v)", update.OriginAS, update.HasOriginAS)
	}
	if len(update.Attributes.Communities) != 1 ||
		update.Attributes.Communities[0] != 0x00010064 {
		t.Fatalf("bad communities: %#v", update.Attributes.Communities)
	}
}

func TestParseValidWithdrawnRoutes(t *testing.T) {
	withdrawn := bgpsec.EncodePrefix(mustPrefix("203.0.113.0/24"))
	msg := buildUpdate(withdrawn, nil, nil)

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(update.WithdrawnRoutes) != 1 ||
		update.WithdrawnRoutes[0] != mustPrefix("203.0.113.0/24") {
		t.Fatalf("bad withdrawn routes: %#v", update.WithdrawnRoutes)
	}
}

func TestParseIPv6MPReach(t *testing.T) {
	prefix := mustPrefix("2001:db8::/32")
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(asPathAttr(4, bgpsec.ASSegment{
		Type: bgpsec.ASSequence, ASNs: []uint32{64510},
	}))
	attrs.Write(mpReachIPv6("2001:db8::1", prefix))

	msg := buildUpdate(nil, attrs.Bytes(), nil)
	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	mp := update.Attributes.MPReach
	if mp == nil || mp.AFI != 2 || mp.SAFI != 1 {
		t.Fatalf("bad MP_REACH: %#v", mp)
	}
	if mp.NextHop.String() != "2001:db8::1" {
		t.Fatalf("bad IPv6 next hop: %s", mp.NextHop)
	}
	if len(mp.NLRI) != 1 || mp.NLRI[0] != prefix {
		t.Fatalf("bad IPv6 NLRI: %#v", mp.NLRI)
	}
	if !update.HasOriginAS || update.OriginAS != 64510 {
		t.Fatalf("bad origin: %d", update.OriginAS)
	}
}

func TestHeaderValidation(t *testing.T) {
	base := buildUpdate(nil, originAttr(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))

	t.Run("bad marker", func(t *testing.T) {
		corrupt := append([]byte(nil), base...)
		corrupt[0] = 0x00
		if _, err := bgpsec.ParseUpdate(corrupt); !errors.Is(err, bgpsec.ErrBadMarker) {
			t.Fatalf("expected ErrBadMarker, got %v", err)
		}
	})

	t.Run("truncated", func(t *testing.T) {
		if _, err := bgpsec.ParseUpdate(base[:18]); !errors.Is(err, bgpsec.ErrTruncatedMessage) {
			t.Fatalf("expected ErrTruncatedMessage, got %v", err)
		}
	})

	t.Run("length out of range", func(t *testing.T) {
		corrupt := append([]byte(nil), base...)
		corrupt[16], corrupt[17] = 0x00, 0x10
		if _, err := bgpsec.ParseUpdate(corrupt); !errors.Is(err, bgpsec.ErrBadLength) {
			t.Fatalf("expected ErrBadLength, got %v", err)
		}
	})

	t.Run("declared length mismatch", func(t *testing.T) {
		corrupt := append([]byte(nil), base...)
		corrupt[17]++
		if _, err := bgpsec.ParseUpdate(corrupt); !errors.Is(err, bgpsec.ErrLengthMismatch) {
			t.Fatalf("expected ErrLengthMismatch, got %v", err)
		}
	})

	t.Run("wrong type", func(t *testing.T) {
		corrupt := append([]byte(nil), base...)
		corrupt[18] = 1
		if _, err := bgpsec.ParseUpdate(corrupt); !errors.Is(err, bgpsec.ErrBadType) {
			t.Fatalf("expected ErrBadType, got %v", err)
		}
	})
}

func TestAttributeOverflow(t *testing.T) {
	smuggled := attrHeader(0x40, bgpsec.AttrOrigin, 200)
	smuggled = append(smuggled, 0)
	msg := buildUpdate(nil, smuggled, nil)
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrAttributeOverflow) {
		t.Fatalf("expected ErrAttributeOverflow, got %v", err)
	}
}

func TestTotalAttributeLengthOverflow(t *testing.T) {
	body := bytes.Buffer{}
	body.Write([]byte{0, 0})
	body.Write([]byte{0, 200})
	body.Write(originAttr())

	msg := bytes.Buffer{}
	for i := 0; i < 16; i++ {
		msg.WriteByte(0xFF)
	}
	msg.Write(uint16Bytes(19 + body.Len()))
	msg.WriteByte(2)
	msg.Write(body.Bytes())

	if _, err := bgpsec.ParseUpdate(msg.Bytes()); !errors.Is(err, bgpsec.ErrAttributeOverflow) {
		t.Fatalf("expected ErrAttributeOverflow, got %v", err)
	}
}

func TestDuplicateSingleValuedAttribute(t *testing.T) {
	attrs := bytes.NewBuffer(originAttr())
	attrs.Write(originAttr())
	msg := buildUpdate(nil, attrs.Bytes(),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrDuplicateAttribute) {
		t.Fatalf("expected ErrDuplicateAttribute, got %v", err)
	}
}

func TestFlagMismatch(t *testing.T) {
	badOptional := append(attrHeader(0x80, bgpsec.AttrOrigin, 1), 0)
	msg := buildUpdate(nil, badOptional,
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrFlagMismatch) {
		t.Fatalf("expected ErrFlagMismatch, got %v", err)
	}

	badPartial := append(attrHeader(0x60, bgpsec.AttrOrigin, 1), 0)
	msg = buildUpdate(nil, badPartial,
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrFlagMismatch) {
		t.Fatalf("expected ErrFlagMismatch for Partial, got %v", err)
	}

	badReserved := append(attrHeader(0x41, bgpsec.AttrOrigin, 1), 0)
	msg = buildUpdate(nil, badReserved,
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
		t.Fatalf("expected ErrMalformedAttribute, got %v", err)
	}
}

func TestMalformedAttributeValues(t *testing.T) {
	t.Run("origin bad value", func(t *testing.T) {
		bad := append(attrHeader(0x40, bgpsec.AttrOrigin, 1), 9)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
			t.Fatalf("got %v", err)
		}
	})

	t.Run("next hop wrong length", func(t *testing.T) {
		bad := append(attrHeader(0x40, bgpsec.AttrNextHop, 3), 1, 2, 3)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
			t.Fatalf("got %v", err)
		}
	})

	t.Run("atomic aggregate non-empty", func(t *testing.T) {
		bad := append(attrHeader(0x40, bgpsec.AttrAtomicAgg, 1), 0)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
			t.Fatalf("got %v", err)
		}
	})

	t.Run("communities not multiple of four", func(t *testing.T) {
		bad := append(attrHeader(0xC0, bgpsec.AttrCommunities, 2), 0, 1)
		if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
			t.Fatalf("got %v", err)
		}
	})
}

func TestIllegalPrefixMask(t *testing.T) {
	// IPv4 prefix with mask length 33 is illegal.
	illegal := []byte{33, 255, 255, 255, 255, 255}
	msg := buildUpdate(nil, originAttr(), illegal)
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrBadPrefix) {
		t.Fatalf("expected ErrBadPrefix, got %v", err)
	}

	// Truncated prefix payload.
	truncated := []byte{24, 192, 0}
	msg = buildUpdate(nil, originAttr(), truncated)
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrTruncatedMessage) {
		t.Fatalf("expected ErrTruncatedMessage, got %v", err)
	}
}

func TestUnknownWellKnownAttributeRejected(t *testing.T) {
	// Type 99 marked as well-known (optional bit clear) must be rejected.
	bad := attrHeader(0x40, 99, 2)
	bad = append(bad, 0, 0)
	if _, err := bgpsec.ParseUpdate(buildUpdate(nil, bad, nil)); !errors.Is(err, bgpsec.ErrUnknownAttribute) {
		t.Fatalf("expected ErrUnknownAttribute, got %v", err)
	}
}

func TestUnknownOptionalAttributeSkipped(t *testing.T) {
	// Unknown optional transitive attribute is skipped with a Notice.
	unknown := append(attrHeader(0xC0, 99, 3), 1, 2, 3)
	msg := buildUpdate(nil, unknown, nil)
	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	found := false
	for _, notice := range update.Notices() {
		if notice.Code == "unknown-optional-attr" && notice.Attr == 99 {
			found = true
		}
	}
	if !found {
		t.Fatalf("expected unknown-optional-attr notice, got %#v", update.Notices())
	}
}

func TestExtendedLengthAttribute(t *testing.T) {
	// COMMUNITIES with the Extended Length bit set and a 2-octet length.
	flags := uint8(0xC0 | bgpsec.FlagExtendedLength)
	header := attrHeader(flags, bgpsec.AttrCommunities, 8)
	value := []byte{0, 1, 0, 100, 0, 2, 0, 200}
	msg := buildUpdate(nil, append(header, value...), nil)

	update, err := bgpsec.ParseUpdate(msg)
	if err != nil {
		t.Fatalf("unexpected error: %v", err)
	}
	if len(update.Attributes.Communities) != 2 {
		t.Fatalf("expected 2 communities, got %d", len(update.Attributes.Communities))
	}
}

func TestMissingMandatoryAttribute(t *testing.T) {
	// NLRI present but ORIGIN/AS_PATH missing.
	msg := buildUpdate(nil, nextHopAttr("10.0.0.1"),
		bgpsec.EncodePrefix(mustPrefix("192.0.2.0/24")))
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrMalformedAttribute) {
		t.Fatalf("expected ErrMalformedAttribute, got %v", err)
	}
}

func TestWithdrawnLengthOverflow(t *testing.T) {
	body := bytes.Buffer{}
	body.Write([]byte{0, 50}) // claims 50 withdrawn bytes
	body.Write([]byte{24, 192, 0, 2})

	msg := bytes.Buffer{}
	for i := 0; i < 16; i++ {
		msg.WriteByte(0xFF)
	}
	msg.Write(uint16Bytes(19 + body.Len()))
	msg.WriteByte(2)
	msg.Write(body.Bytes())

	if _, err := bgpsec.ParseUpdate(msg.Bytes()); !errors.Is(err, bgpsec.ErrAttributeOverflow) {
		t.Fatalf("expected ErrAttributeOverflow, got %v", err)
	}
}

func TestBodyTooShortForLengths(t *testing.T) {
	// Header is valid but the UPDATE body cannot even hold the two length
	// fields that follow the (empty) withdrawn routes.
	msg := make([]byte, 20)
	for i := 0; i < 16; i++ {
		msg[i] = 0xFF
	}
	msg[16], msg[17] = 0, 20 // length 20
	msg[18] = 2
	if _, err := bgpsec.ParseUpdate(msg); !errors.Is(err, bgpsec.ErrTruncatedMessage) {
		t.Fatalf("expected ErrTruncatedMessage, got %v", err)
	}
}
