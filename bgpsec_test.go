package bgpsec

import (
	"crypto/ecdsa"
	"encoding/hex"
	"testing"
)

func mustDecodeHex(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatalf("bad hex %q: %v", s, err)
	}
	return b
}

func requireCode(t *testing.T, err error, want RejectCode) {
	t.Helper()
	if err == nil {
		t.Fatalf("expected rejection code %s but verification succeeded", want)
	}
	if got := CodeFromError(err); got != want {
		t.Fatalf("reject code = %q, want %q (err: %v)", got, want, err)
	}
}

func keyStoreFor(t *testing.T, keys ...*ecdsa.PrivateKey) MemoryKeyStore {
	t.Helper()
	ks := MemoryKeyStore{}
	for _, k := range keys {
		if _, err := ks.Put(&k.PublicKey); err != nil {
			t.Fatalf("register key: %v", err)
		}
	}
	return ks
}

// TestBuildToBeSignedGolden locks the exact RFC 8205 Figure 8 byte layout for
// a two-hop IPv4 route. Any reordering of pCount/Flags/ASN, AFI/SAFI or the
// NLRI length will fail this test.
func TestBuildToBeSignedGolden(t *testing.T) {
	prefix := mustParseCIDR(t, "192.0.2.0/24")
	segments := []SecureSegment{
		{PCount: 1, Flags: 0, ASN: 64500}, // immediate sender (wire index 0)
		{PCount: 1, Flags: 0, ASN: 64496}, // origin
	}
	const localAS = 65000

	// Hop 0 (AS 64500) targets the receiving daemon AS 65000 and covers the
	// whole path [64500, 64496].
	got0 := BuildToBeSigned(localAS, segments, AlgoSuiteECDSAP256SHA256, prefix)
	want0 := mustDecodeHex(t, "0000FDE8"+ // Target AS 65000
		"01000000FBF4"+ // seg 64500: pCount=1 Flags=0 ASN=64500 (0x0000FBF4)
		"01000000FBF0"+ // seg 64496: pCount=1 Flags=0 ASN=64496
		"01"+ // Algorithm Suite ID 1
		"0001"+ // AFI IPv4
		"01"+ // SAFI unicast
		"18"+ // NLRI length 24 bits
		"C00002") // 192.0.2.0
	if !equalBytes(got0, want0) {
		t.Fatalf("hop0 to_be_signed mismatch\n got: %s\nwant: %s", hex.EncodeToString(got0), hex.EncodeToString(want0))
	}

	// Hop 1 (origin AS 64496) targets its downstream peer AS 64500 and covers
	// only its own segment.
	got1 := BuildToBeSigned(segments[0].ASN, segments[1:], AlgoSuiteECDSAP256SHA256, prefix)
	want1 := mustDecodeHex(t, "0000FBF4"+ // Target AS 64500
		"01000000FBF0"+ // origin segment 64496
		"01"+"0001"+"01"+"18"+"C00002")
	if !equalBytes(got1, want1) {
		t.Fatalf("hop1 to_be_signed mismatch\n got: %s\nwant: %s", hex.EncodeToString(got1), hex.EncodeToString(want1))
	}
}

func mustParseCIDR(t *testing.T, s string) Prefix {
	t.Helper()
	p, err := ParsePrefixString(s)
	if err != nil {
		t.Fatalf("parse CIDR %q: %v", s, err)
	}
	return p
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestMultiHopBGPsecFullVerification covers the required happy path: a three-hop
// BGPsec UPDATE with independent P-256 keys per AS verifies every signature.
func TestMultiHopBGPsecFullVerification(t *testing.T) {
	keySender, _ := GenerateP256Key()  // AS 64500 (immediate peer)
	keyTransit, _ := GenerateP256Key() // AS 65536
	keyOrigin, _ := GenerateP256Key()  // AS 64496
	keys := keyStoreFor(t, keySender, keyTransit, keyOrigin)

	prefix := mustParseCIDR(t, "192.0.2.0/24")
	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: keySender},
			{ASN: 65536, Key: keyTransit},
			{ASN: 64496, Key: keyOrigin},
		},
	})
	if err != nil {
		t.Fatalf("build update: %v", err)
	}

	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatalf("parse update: %v", err)
	}
	if !u.HasBGPsec || u.HasASPath {
		t.Fatalf("expected BGPsec-only UPDATE, got bgpsec=%v aspath=%v", u.HasBGPsec, u.HasASPath)
	}
	if got := []uint32{u.BGPsec.Segments[0].ASN, u.BGPsec.Segments[1].ASN, u.BGPsec.Segments[2].ASN}; got[0] != 64500 || got[1] != 65536 || got[2] != 64496 {
		t.Fatalf("wire segment order = %v", got)
	}
	if len(u.BGPsec.Blocks) != 1 || len(u.BGPsec.Blocks[0].Segments) != 3 {
		t.Fatalf("expected 1 block with 3 signature segments")
	}

	roas := NewROATable()
	if err := roas.AddROA(64496, "192.0.2.0/24", 24); err != nil {
		t.Fatal(err)
	}

	opts := Options{
		LocalASN: 65000,
		PeerASN:  64500,
		Keys:     keys,
		ROAs:     roas,
		Strict:   true,
		KnownBGPSECPeers: map[uint32]bool{
			64500: true,
		},
	}
	report, err := Verify(u, opts)
	if err != nil {
		t.Fatalf("Verify rejected valid multi-hop route: %v", err)
	}
	if !report.Accepted {
		t.Fatalf("report not accepted: code=%s reason=%s", report.Code, report.Reason)
	}
	if len(report.Hops) != 3 {
		t.Fatalf("expected 3 hop reports, got %d", len(report.Hops))
	}
	wantTargets := []uint32{65000, 64500, 65536}
	for i, hop := range report.Hops {
		if hop.TargetASN != wantTargets[i] {
			t.Errorf("hop %d target AS = %d, want %d", i, hop.TargetASN, wantTargets[i])
		}
		if !hop.KeyFound || !hop.KeyP256 || !hop.SignatureValid {
			t.Errorf("hop %d verification incomplete: keyFound=%v p256=%v valid=%v", i, hop.KeyFound, hop.KeyP256, hop.SignatureValid)
		}
		if len(hop.ToBeSigned) == 0 {
			t.Errorf("hop %d missing to_be_signed bytes", i)
		}
	}
	if report.ROA.State != ROAValid {
		t.Errorf("ROA state = %s, want Valid (%s)", report.ROA.State, report.ROA.Reason)
	}

	// The Guard facade and VerifyRaw entry point must agree.
	guard := NewGuard(opts)
	if !guard.Accept(raw) {
		t.Fatalf("Guard.Accept returned false for valid route")
	}
	if _, err := VerifyRaw(raw, opts); err != nil {
		t.Fatalf("VerifyRaw failed: %v", err)
	}
}

// TestMultiHopIPv6MPReach verifies an IPv6 prefix carried in MP_REACH_NLRI
// (AFI=2/SAFI=1) through a two-hop chain.
func TestMultiHopIPv6MPReach(t *testing.T) {
	keyPeer, _ := GenerateP256Key()
	keyOrigin, _ := GenerateP256Key()
	keys := keyStoreFor(t, keyPeer, keyOrigin)
	prefix := mustParseCIDR(t, "2001:db8:abcd::/64")

	raw, err := BuildBGPsecUpdate(BuildConfig{
		LocalASN: 65000,
		Prefix:   prefix,
		Chain: []ChainHop{
			{ASN: 64500, Key: keyPeer},
			{ASN: 64496, Key: keyOrigin},
		},
	})
	if err != nil {
		t.Fatal(err)
	}
	u, err := ParseUpdate(raw)
	if err != nil {
		t.Fatal(err)
	}
	if u.MPReach == nil || u.MPReach.AFI != AFIIPv6 || u.MPReach.SAFI != SAFIUnicast {
		t.Fatalf("MP_REACH = %+v, want AFI=2 SAFI=1", u.MPReach)
	}
	if len(u.Announced) != 1 || u.Announced[0].String() != "2001:db8:abcd::/64" {
		t.Fatalf("announced = %+v", u.Announced)
	}

	roas := NewROATable()
	if err := roas.AddROA(64496, "2001:db8::/32", 64); err != nil {
		t.Fatal(err)
	}
	r, err := VerifyRaw(raw, Options{LocalASN: 65000, Keys: keys, ROAs: roas})
	if err != nil {
		t.Fatalf("IPv6 BGPsec verification failed: %v", err)
	}
	if !r.Accepted || len(r.Hops) != 2 {
		t.Fatalf("accepted=%v hops=%d code=%s", r.Accepted, len(r.Hops), r.Code)
	}
	if r.ROA.State != ROAValid {
		t.Fatalf("IPv6 ROA state = %s: %s", r.ROA.State, r.ROA.Reason)
	}
}

// TestSKIMatchesCertificateStyle derives the SKI the same way a router
// certificate SKI extension is built (SHA-1 over the uncompressed point).
func TestSKIDerivationStable(t *testing.T) {
	k, err := GenerateP256Key()
	if err != nil {
		t.Fatal(err)
	}
	ski1, err := SKIFromPublicKey(&k.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	ski2, err := SKIFromPublicKey(&k.PublicKey)
	if err != nil {
		t.Fatal(err)
	}
	if ski1 != ski2 || ski1 == ([20]byte{}) {
		t.Fatalf("SKI derivation unstable/zero: %x %x", ski1, ski2)
	}
}
