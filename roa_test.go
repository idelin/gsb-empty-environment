package bgpsec

import (
	"bytes"
	"testing"
)

// TestParseROADERRoundTrip builds a DER RouteOriginAttestation, parses it
// back with the strict parser and checks every triple.
func TestParseROADERRoundTrip(t *testing.T) {
	v4 := mustParseCIDR(t, "192.0.2.0/24")
	v6 := mustParseCIDR(t, "2001:db8::/32")
	entries := []ROAEntry{
		{AFI: AFIIPv4, Prefix: v4, MaxLength: 24},
		{AFI: AFIIPv6, Prefix: v6, MaxLength: 48},
	}
	der := EncodeROA(64496, entries)

	// Sanity: DER must start with SEQUENCE tag and contain the version wrapper.
	if der[0] != 0x30 {
		t.Fatalf("ROA DER must start with SEQUENCE (0x30), got 0x%02x", der[0])
	}

	obj, err := ParseROA(der)
	if err != nil {
		t.Fatalf("ParseROA failed: %v", err)
	}
	if obj.ASN != 64496 {
		t.Fatalf("origin ASN = %d, want 64496", obj.ASN)
	}
	if len(obj.Entries) != 2 {
		t.Fatalf("entries = %d, want 2", len(obj.Entries))
	}
	byFamily := map[uint16]ROAEntry{}
	for _, e := range obj.Entries {
		byFamily[e.AFI] = e
	}
	e4 := byFamily[AFIIPv4]
	if e4.Prefix.String() != "192.0.2.0/24" || e4.MaxLength != 24 {
		t.Errorf("IPv4 ROA entry wrong: %+v", e4)
	}
	e6 := byFamily[AFIIPv6]
	if e6.Prefix.String() != "2001:db8::/32" || e6.MaxLength != 48 {
		t.Errorf("IPv6 ROA entry wrong: %+v", e6)
	}

	// Re-encoding the parsed object must be byte-stable (canonical DER).
	reencoded := EncodeROA(obj.ASN, obj.Entries)
	if !bytes.Equal(der, reencoded) {
		t.Fatalf("ROA re-encode not canonical\n first: %x\nsecond: %x", der, reencoded)
	}
}

// TestParseROARejectsMalformedDER exercises the strict parser.
func TestParseROARejectsMalformedDER(t *testing.T) {
	good := EncodeROA(64496, []ROAEntry{{
		AFI:       AFIIPv4,
		Prefix:    mustParseCIDR(t, "10.0.0.0/8"),
		MaxLength: 24,
	}})
	cases := map[string][]byte{
		"empty":           {},
		"truncated":       good[:len(good)-3],
		"bad outer tag":   append([]byte{0x31}, good[1:]...),
		"trailing bytes":  append(append([]byte(nil), good...), 0x00),
		"indefinite len":  {0x30, 0x80, 0x02, 0x01, 0x00},
		"non-minimal len": {0x30, 0x81, 0x01, 0x02, 0x01, 0x00},
	}
	for name, b := range cases {
		t.Run(name, func(t *testing.T) {
			if _, err := ParseROA(b); err == nil {
				t.Fatalf("expected ParseROA to reject %s", name)
			} else if CodeFromError(err) != CodeROAParse {
				t.Fatalf("%s: code = %q, want %q (err %v)", name, CodeFromError(err), CodeROAParse, err)
			}
		})
	}
}

// TestROAMaxLengthSubPrefixHijack is the core RPKI scenario: a ROA authorizes
// 192.0.2.0/24 up to maxLength 24; a more-specific /25 is Invalid even when
// the origin AS matches.
func TestROAMaxLengthSubPrefixHijack(t *testing.T) {
	table := NewROATable()
	if err := table.AddROA(64496, "192.0.2.0/24", 24); err != nil {
		t.Fatal(err)
	}

	cases := []struct {
		cidr       string
		origin     uint32
		want       ROAState
		wantReason string
	}{
		{"192.0.2.0/24", 64496, ROAValid, ""},
		{"192.0.2.0/25", 64496, ROAInvalid, "maxLength"},
		{"192.0.2.128/25", 64496, ROAInvalid, "maxLength"},
		{"192.0.2.0/24", 64500, ROAInvalid, "origin AS"},
		{"198.51.100.0/24", 64496, ROANotFound, ""},
	}
	for _, tc := range cases {
		p := mustParseCIDR(t, tc.cidr)
		v := table.Check(p, tc.origin)
		if v.State != tc.want {
			t.Errorf("Check(%s, AS%d) = %s (%s), want %s", tc.cidr, tc.origin, v.State, v.Reason, tc.want)
			continue
		}
		if tc.wantReason != "" && !contains(v.Reason, tc.wantReason) {
			t.Errorf("Check(%s) reason %q does not contain %q", tc.cidr, v.Reason, tc.wantReason)
		}
	}

	// IPv6 equivalent.
	v6 := NewROATable()
	if err := v6.AddROA(64496, "2001:db8::/32", 48); err != nil {
		t.Fatal(err)
	}
	if got := v6.Check(mustParseCIDR(t, "2001:db8:1::/48"), 64496); got.State != ROAValid {
		t.Errorf("IPv6 /48 within maxLength should be Valid: %s", got.Reason)
	}
	if got := v6.Check(mustParseCIDR(t, "2001:db8:1::/49"), 64496); got.State != ROAInvalid {
		t.Errorf("IPv6 /49 beyond maxLength 48 should be Invalid: %s", got.Reason)
	}
}

func contains(s, sub string) bool {
	return bytes.Contains([]byte(s), []byte(sub))
}

// TestGuardROAHijackEndToEnd signs a route whose origin matches the ROA but
// whose prefix is more specific than maxLength; the full Guard pipeline must
// reject with CodeROAInvalid even though all BGPsec signatures are valid.
func TestGuardROAHijackEndToEnd(t *testing.T) {
	kPeer, _ := GenerateP256Key()
	kOrigin, _ := GenerateP256Key()
	keys := keyStoreFor(t, kPeer, kOrigin)

	hijackPrefix := mustParseCIDR(t, "10.0.0.0/25") // more specific than ROA /24 max 24
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   hijackPrefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: kPeer},
			{ASN: 64496, Key: kOrigin},
		},
	})
	if err != nil {
		t.Fatal(err)
	}

	roas := NewROATable()
	if err := roas.AddROA(64496, "10.0.0.0/24", 24); err != nil {
		t.Fatal(err)
	}
	guard := NewGuard(Options{LocalASN: 65000, Keys: keys, ROAs: roas})
	r, err := guard.Check(raw)
	requireCode(t, err, CodeROAInvalid)
	if r == nil || r.ROA.State != ROAInvalid {
		t.Fatalf("expected ROA Invalid verdict in report, got %+v", r)
	}

	// Same cryptographically valid packet is admitted when the ROA maxLength
	// permits the /25.
	roas2 := NewROATable()
	if err := roas2.AddROA(64496, "10.0.0.0/24", 25); err != nil {
		t.Fatal(err)
	}
	guard2 := NewGuard(Options{LocalASN: 65000, Keys: keys, ROAs: roas2})
	if !guard2.Accept(raw) {
		_, verr := guard2.Check(raw)
		t.Fatalf("route within raised maxLength should be accepted: %v", verr)
	}
}

// TestParseROAFromDERBytesLiteral parses a hand-assembled minimal ROA DER
// (version + ASN 64496 + one 198.51.100.0/24 max 24 entry).
func TestParseROAFromLiteralDER(t *testing.T) {
	der := mustDecodeHex(t,
		// RouteOriginAttestation for AS 64496 authorizing 198.51.100.0/24 maxLength 24.
		"3020"+ // outer SEQUENCE len 32
			"A003020100"+ // [0] EXPLICIT version INTEGER 0
			"02040000FBF0"+ // asID INTEGER 64496
			"3013"+ // ipAddrBlocks SEQUENCE len 19
			"3011"+ // IPAddressFamily SEQUENCE len 17
			"04020001"+ // addressFamily OCTET STRING AFI=IPv4
			"300B"+ // addresses SEQUENCE len 11
			"3009"+ // IPAddress SEQUENCE len 9
			"030400C63364"+ // addressPrefix BIT STRING: 0 unused bits, C6 33 64 = 198.51.100/24
			"020118") // prefixLength/maxLength INTEGER 24
	obj, err := ParseROA(der)
	if err != nil {
		t.Fatalf("literal ROA parse failed: %v", err)
	}
	if obj.ASN != 64496 || len(obj.Entries) != 1 {
		t.Fatalf("unexpected ROA: %+v", obj)
	}
	e := obj.Entries[0]
	if e.Prefix.String() != "198.51.100.0/24" || e.MaxLength != 24 {
		t.Fatalf("entry = %s max=%d", e.Prefix.String(), e.MaxLength)
	}
}

// TestROAAdvisoryMode reports ROA Invalid without rejecting when ROAAdvisory
// is set, while the default policy blocks it.
func TestROAAdvisoryMode(t *testing.T) {
	kPeer, _ := GenerateP256Key()
	kOrigin, _ := GenerateP256Key()
	keys := keyStoreFor(t, kPeer, kOrigin)
	prefix := mustParseCIDR(t, "10.0.0.0/25")
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: kPeer},
			{ASN: 64496, Key: kOrigin},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	roas := NewROATable()
	if err := roas.AddROA(64496, "10.0.0.0/24", 24); err != nil {
		t.Fatal(err)
	}

	// Default: Invalid blocked.
	if _, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys, ROAs: roas}); CodeFromError(err) != CodeROAInvalid {
		t.Fatalf("default policy should block ROA Invalid, got code=%q err=%v", CodeFromError(err), err)
	}

	// Advisory: crypto passes, verdict retained, route accepted.
	r, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys, ROAs: roas, ROAAdvisory: true})
	if err != nil {
		t.Fatalf("advisory mode should not reject: %v", err)
	}
	if !r.Accepted || r.ROA.State != ROAInvalid {
		t.Fatalf("advisory report accepted=%v roa=%s", r.Accepted, r.ROA.State)
	}
}
