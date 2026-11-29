package quicsec

import (
	"errors"
	"testing"
)

const (
	draft29 uint32 = 0xff00001d
	grease1 uint32 = 0x1a2a3a4a
)

func TestParseVersionNegotiationValid(t *testing.T) {
	dcid := []byte{1, 2, 3, 4, 5, 6, 7, 8}
	scid := []byte{0xa1, 0xa2, 0xa3, 0xa4}
	dg := buildVN(dcid, scid, Version1, Version2, grease1)

	vn, err := ParseVersionNegotiation(dg)
	if err != nil {
		t.Fatalf("ParseVersionNegotiation: %v", err)
	}
	if string(vn.DCID) != string(dcid) || string(vn.SCID) != string(scid) {
		t.Fatalf("CIDs mismatch: %+v", vn)
	}
	if len(vn.Versions) != 3 || vn.Versions[0] != Version1 || vn.Versions[2] != grease1 {
		t.Fatalf("versions mismatch: %x", vn.Versions)
	}

	clean := FilterGreasedVersions(vn.Versions)
	if len(clean) != 2 || clean[0] != Version1 || clean[1] != Version2 {
		t.Fatalf("grease filter wrong: %x", clean)
	}
}

func TestParseVersionNegotiationMalformed(t *testing.T) {
	good := buildVN([]byte{1}, []byte{2}, Version1)

	cases := map[string][]byte{
		"truncated header":      good[:6],
		"short header form":     flipByte(good, 0, 0x80),
		"nonzero version field": withVersion(good, 0x00000001),
		"empty version list":    buildVN([]byte{1}, []byte{2}),
		"misaligned list":       append(buildVN([]byte{1}, []byte{2}), 1, 2, 3),
		"zero version entry":    buildVN([]byte{1}, []byte{2}, VersionNegotiation),
		"oversized dcid":        vnWithCIDLen(good, true, 21),
		"truncated dcid":        vnWithCIDLen(good, true, 20),
	}
	for name, raw := range cases {
		t.Run(name, func(t *testing.T) {
			if _, err := ParseVersionNegotiation(raw); !errors.Is(err, ErrVersionNegotiation) {
				t.Fatalf("%s: err = %v, want ErrVersionNegotiation", name, err)
			}
		})
	}
}

func TestVersionInformationTransportParameter(t *testing.T) {
	vi := VersionInformation{Chosen: Version1, Others: []uint32{Version2, grease1}}
	raw := EncodeVersionInformation(vi)

	dec, err := DecodeVersionInformation(raw)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if dec.Chosen != Version1 || len(dec.Others) != 2 || dec.Others[0] != Version2 {
		t.Fatalf("decode mismatch: %+v", dec)
	}

	if _, err := DecodeVersionInformation([]byte{1, 2, 3}); !errors.Is(err, ErrTransportParam) {
		t.Fatalf("bad length err = %v", err)
	}
	if _, err := DecodeVersionInformation(EncodeVersionInformation(
		VersionInformation{Chosen: grease1})); !errors.Is(err, ErrTransportParam) {
		t.Fatal("grease chosen version must be rejected")
	}

	// Round-trip through a transport parameter block (id 0x00).
	block := mustAppendVarInt(nil, 0) // version_information id
	block = mustAppendVarInt(block, uint64(len(raw)))
	block = append(block, raw...)
	found, err := FindTransportParameter(block, 0)
	if err != nil {
		t.Fatal(err)
	}
	if string(found) != string(raw) {
		t.Fatal("transport parameter lookup mismatch")
	}
	missing, err := FindTransportParameter(block, 0x10)
	if err != nil || missing != nil {
		t.Fatalf("missing param: value=%v err=%v", missing, err)
	}
	if _, err := FindTransportParameter([]byte{0x00, 0xff}, 0); !errors.Is(err, ErrTransportParam) {
		t.Fatalf("corrupt block err = %v", err)
	}
}

func TestValidateNegotiationAcceptsHonestServer(t *testing.T) {
	policy := DefaultVersionPolicy()
	vi := &VersionInformation{Chosen: Version1, Others: []uint32{Version2, grease1}}
	vn, err := ParseVersionNegotiation(buildVN([]byte{1}, []byte{2}, Version1, Version2, grease1))
	if err != nil {
		t.Fatal(err)
	}
	// Server supports only v2 here; client selects v2 from the VN packet.
	if err := policy.ValidateNegotiation(vn, vi, Version2); err != nil {
		t.Fatalf("honest negotiation rejected: %v", err)
	}
}

func TestValidateNegotiationBlocksForgedVersion(t *testing.T) {
	policy := DefaultVersionPolicy()
	// Authenticated server claims support for v1 + v2 only.
	vi := &VersionInformation{Chosen: Version1, Others: []uint32{Version2}}

	// Attacker injects a VN advertising v2 plus a draft version.
	vn, err := ParseVersionNegotiation(buildVN([]byte{1}, []byte{2}, Version2, draft29))
	if err != nil {
		t.Fatal(err)
	}
	err = policy.ValidateNegotiation(vn, vi, draft29)
	if !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("draft rollback err = %v, want ErrVersionDowngrade", err)
	}

	// Attacker invents a version the real server never advertised.
	forged, err := ParseVersionNegotiation(buildVN([]byte{1}, []byte{2}, Version2, 0xdeadbeef))
	if err != nil {
		t.Fatal(err)
	}
	if err := policy.ValidateNegotiation(forged, vi, Version2); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("forged version err = %v", err)
	}
}

func TestValidateNegotiationPolicyAndSelectionChecks(t *testing.T) {
	policy := DefaultVersionPolicy()
	vi := &VersionInformation{
		Chosen: Version1,
		Others: []uint32{Version2, draft29}, // server itself mentions the draft
	}

	// Even when the authenticated server mentions a draft, the default
	// policy refuses to downgrade to it.
	vn, _ := ParseVersionNegotiation(buildVN([]byte{1}, []byte{2}, Version1, draft29))
	if err := policy.ValidateNegotiation(vn, vi, draft29); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("draft selection err = %v", err)
	}

	// Selecting a version not present in the VN packet is rejected.
	if err := policy.ValidateNegotiation(vn, vi, Version2); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("off-list selection err = %v", err)
	}

	// Explicit draft allowance plus matching server support accepts it.
	loose := DefaultVersionPolicy()
	loose.AllowDrafts = true
	loose.Allowed[draft29] = true
	if err := loose.ValidateNegotiation(vn, vi, draft29); err != nil {
		t.Fatalf("explicit draft policy rejected: %v", err)
	}

	// Grease-only negotiation offers nothing usable.
	greaseOnly, _ := ParseVersionNegotiation(buildVN([]byte{1}, []byte{2}, grease1))
	if err := policy.ValidateNegotiation(greaseOnly, vi, Version1); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("grease-only err = %v", err)
	}

	// Selecting a greasing version is always rejected.
	if err := policy.ValidateNegotiation(vn, vi, grease1); !errors.Is(err, ErrVersionDowngrade) {
		t.Fatalf("grease chosen err = %v", err)
	}
}

func TestVersionClassifiers(t *testing.T) {
	if !IsGreasingVersion(0x0a1a2a3a) || IsGreasingVersion(Version1) {
		t.Fatal("grease classifier wrong")
	}
	if !IsDraftVersion(draft29) || IsDraftVersion(Version1) {
		t.Fatal("draft classifier wrong")
	}
	p := DefaultVersionPolicy()
	if !p.IsAllowed(Version1) || p.IsAllowed(draft29) || !p.IsAllowed(grease1) {
		t.Fatal("default policy classification wrong")
	}
}

// --- small byte-level helpers for malformed VN packets ---

func flipByte(b []byte, idx, mask int) []byte {
	out := append([]byte(nil), b...)
	out[idx] &^= byte(mask)
	return out
}

func withVersion(b []byte, v uint32) []byte {
	out := append([]byte(nil), b...)
	out[1] = byte(v >> 24)
	out[2] = byte(v >> 16)
	out[3] = byte(v >> 8)
	out[4] = byte(v)
	return out
}

// vnWithCIDLen rewrites the DCID length byte of a VN packet and trims the
// remainder so the payload is inconsistent with the declared length.
func vnWithCIDLen(b []byte, dcid bool, length int) []byte {
	out := append([]byte(nil), b...)
	idx := 5
	if !dcid {
		idx += 1 + int(b[5])
	}
	out[idx] = byte(length)
	// Keep only a couple of bytes after the length field -> truncation.
	if len(out) > idx+2 {
		out = out[:idx+2]
	}
	return out
}
