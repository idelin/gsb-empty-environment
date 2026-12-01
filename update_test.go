package bgpsec

import (
	"testing"
)

// TestParseUpdateWithdrawnAndAttributes builds an UPDATE with withdrawn IPv4
// prefixes plus ORIGIN/AS_PATH/MP_REACH attributes and checks decoding.
func TestParseUpdateWithdrawnAndAttributes(t *testing.T) {
	withdrawn := []Prefix{
		mustParseCIDR(t, "198.51.100.0/24"),
		mustParseCIDR(t, "203.0.113.0/32"),
		mustParseCIDR(t, "192.0.2.0/8"),
	}
	prefix := mustParseCIDR(t, "2001:db8:1::/48")

	var attrs []byte
	attrs = append(attrs, EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x02})...) // ORIGIN incomplete
	attrs = append(attrs, EncodePathAttr(AttrFlagTransitive, AttrTypeASPath,
		EncodeASPathValue([]uint32{64500, 64496}, 2))...)
	attrs = append(attrs, EncodePathAttr(AttrFlagOptional, AttrTypeMPReachNLRI,
		EncodeMPReach(AFIIPv6, SAFIUnicast, nil, []Prefix{prefix}))...)

	raw := BuildUpdateMessage(encodePrefixes(withdrawn), attrs, nil)
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatalf("ParseUpdate: %v", err)
	}
	if u.Length != uint16(len(raw)) {
		t.Errorf("Length field %d != frame %d", u.Length, len(raw))
	}
	if len(u.Withdrawn) != 3 {
		t.Fatalf("withdrawn count = %d, want 3", len(u.Withdrawn))
	}
	wantWithdrawn := []string{"198.51.100.0/24", "203.0.113.0/32", "192.0.0.0/8"}
	for i, w := range u.Withdrawn {
		if w.String() != wantWithdrawn[i] {
			t.Errorf("withdrawn[%d] = %s, want %s", i, w.String(), wantWithdrawn[i])
		}
	}
	if len(u.Attributes) != 3 {
		t.Fatalf("attributes = %d, want 3", len(u.Attributes))
	}
	if u.ASPath == nil || u.ASPath.Origin() != 64496 {
		t.Fatalf("AS_PATH origin = %+v", u.ASPath)
	}
	if u.MPReach == nil || u.MPReach.AFI != AFIIPv6 || len(u.MPReach.NextHop) != 16 {
		t.Fatalf("MP_REACH decode wrong: %+v", u.MPReach)
	}
	if len(u.Announced) != 1 || u.Announced[0].String() != "2001:db8:1::/48" {
		t.Fatalf("announced = %+v", u.Announced)
	}
}

// TestParseLegacyIPv4NLRI verifies the traditional UPDATE-body NLRI path.
func TestParseLegacyIPv4NLRI(t *testing.T) {
	prefix := mustParseCIDR(t, "10.1.2.0/23")
	attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0x00})
	raw := BuildUpdateMessage(nil, attrs, prefix.Encoding())
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatal(err)
	}
	if len(u.NLRI) != 1 || u.NLRI[0].String() != "10.1.2.0/23" {
		t.Fatalf("legacy NLRI = %+v", u.NLRI)
	}
	if len(u.Announced) != 1 || u.Announced[0].String() != "10.1.2.0/23" {
		t.Fatalf("announced = %+v", u.Announced)
	}
}

// TestParseUpdateMalformed ensures the parser never panics and returns
// CodeParseUpdate for bad frames.
func TestParseUpdateMalformed(t *testing.T) {
	good := BuildUpdateMessage(nil,
		EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0}),
		mustParseCIDR(t, "192.0.2.0/24").Encoding())

	cases := []struct {
		name string
		raw  []byte
	}{
		{"too short", make([]byte, 10)},
		{"bad marker", func() []byte { b := append([]byte(nil), good...); b[0] = 0x00; return b }()},
		{"length too big", func() []byte { b := append([]byte(nil), good...); b[16], b[17] = 0xFF, 0xFF; return b }()},
		{"wrong type", func() []byte { b := append([]byte(nil), good...); b[18] = 3; return b }()},
		{"truncated attr", good[:len(good)-5]},
		{"bad prefix len", func() []byte {
			// Build a frame whose NLRI declares /33 for IPv4.
			attrs := EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0})
			return BuildUpdateMessage(nil, attrs, []byte{33, 0xC0, 0x00, 0x02, 0x00})
		}()},
		{"attr length overrun", func() []byte {
			// Attribute region length field claims more than present.
			b := BuildUpdateMessage(nil, EncodePathAttr(AttrFlagTransitive, AttrTypeOrigin, []byte{0}), nil)
			// Total attr length is at offset 21-22; inflate it.
			b[21], b[22] = 0x00, 0x99
			return b
		}()},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			u, err := ParseUpdate(tc.raw)
			if err == nil {
				t.Fatalf("expected parse error for %s (u=%+v)", tc.name, u)
			}
			if CodeFromError(err) != CodeParseUpdate {
				t.Fatalf("%s: code=%q want %q (err=%v)", tc.name, CodeFromError(err), CodeParseUpdate, err)
			}
		})
	}
}

// TestBGPsecAttributeRoundTrip encodes a path and parses the attribute value
// directly, including extended-length framing for large values.
func TestBGPsecAttributeRoundTrip(t *testing.T) {
	k0, _ := GenerateP256Key()
	k1, _ := GenerateP256Key()
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   mustParseCIDR(t, "192.0.2.0/24"),
		Chain: []ChainHop{
			{ASN: 64500, Key: k0},
			{ASN: 64496, Key: k1},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatal(err)
	}
	var attr *PathAttribute
	for i := range u.Attributes {
		if u.Attributes[i].TypeCode == AttrTypeBGPsecPath {
			attr = &u.Attributes[i]
		}
	}
	if attr == nil {
		t.Fatal("BGPsec_Path attribute not found")
	}
	if attr.Flags != AttrFlagOptional {
		t.Errorf("BGPsec attr flags = 0x%02x, want 0x%02x (optional non-transitive)", attr.Flags, AttrFlagOptional)
	}
	// Re-parsing the raw value must yield identical segments.
	reparsed, err := ParseBGPsecPath(attr.Value)
	if err != nil {
		t.Fatalf("reparse BGPsec value: %v", err)
	}
	if len(reparsed.Segments) != 2 || reparsed.Segments[0].ASN != 64500 || reparsed.Segments[1].ASN != 64496 {
		t.Fatalf("reparsed segments wrong: %+v", reparsed.Segments)
	}
}

// TestPrefixCoverageSemantics exercises the ROA-style prefix containment used
// by the ROA table.
func TestPrefixCoverageSemantics(t *testing.T) {
	root := mustParseCIDR(t, "10.0.0.0/8")
	sub := mustParseCIDR(t, "10.1.2.0/24")
	other := mustParseCIDR(t, "11.0.0.0/8")
	if !root.Contains(sub) {
		t.Error("10.0.0.0/8 should contain 10.1.2.0/24")
	}
	if root.Contains(other) {
		t.Error("10.0.0.0/8 must not contain 11.0.0.0/8")
	}
	// Same length but different bits.
	a := mustParseCIDR(t, "192.0.2.0/24")
	b := mustParseCIDR(t, "192.0.3.0/24")
	if a.Contains(b) {
		t.Error("192.0.2.0/24 must not contain 192.0.3.0/24")
	}
	// IPv4/IPv6 families never match.
	v4 := mustParseCIDR(t, "0.0.0.0/0")
	v6 := mustParseCIDR(t, "::/0")
	if v4.Contains(v6) || v6.Contains(v4) {
		t.Error("AFI mismatch must not contain")
	}
}
