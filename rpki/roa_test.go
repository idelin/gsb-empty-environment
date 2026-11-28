package rpki

import (
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
)

func TestROAValidContainment(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8", "2001:db8::/32"},
		[]string{"10.10.0.0/16", "2001:db8:1::/48"}, false)

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{
		roaPrefix("10.10.1.0/24"),
		roaPrefix("2001:db8:1:2::/64"),
	}), ee, eeKey)

	roa, err := NewValidator().VerifyROA(signed, ca)
	if err != nil {
		t.Fatalf("valid ROA rejected: %v", err)
	}
	if roa.ASID != 64500 || len(roa.Prefixes) != 2 {
		t.Fatalf("unexpected ROA: %+v", roa)
	}
}

func TestROAOutsideEEAuthorization(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{
		roaPrefix("10.11.0.0/16"),
	}), ee, eeKey)

	if _, err := NewValidator().VerifyROA(signed, ca); !errors.Is(err, ErrROAUnauthorized) {
		t.Fatalf("expected ErrROAUnauthorized, got %v", err)
	}
}

func TestEEOutsideParentAuthorization(t *testing.T) {
	caKey, eeKey := rsaKey(), rsaKey()
	ca := createCA(caKey, buildIPAddrBlocksExtension("10.0.0.0/8"), 1)
	// EE claims 192.0.2.0/24 which the parent CA never authorized.
	ee := createEE(eeKey, ca, caKey, buildIPAddrBlocksExtension("192.0.2.0/24"), 2)

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{
		roaPrefix("192.0.2.0/24"),
	}), ee, eeKey)

	if _, err := NewValidator().VerifyROA(signed, ca); !errors.Is(err, ErrEEUnauthorizedByCA) {
		t.Fatalf("expected ErrEEUnauthorizedByCA, got %v", err)
	}
}

func TestMalformedMaxLength(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)

	p := roaPrefix("10.10.0.0/16")
	bad := 8
	p.HasMaxLength = true
	p.MaxLength = bad
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{p}), ee, eeKey)

	if _, err := NewValidator().VerifyROA(signed, ca); !errors.Is(err, ErrROAMaxLength) {
		t.Fatalf("expected ErrROAMaxLength, got %v", err)
	}

	// maxLength above the family maximum must be rejected too.
	p6 := roaPrefix("2001:db8:1::/48")
	tooBig := 129
	p6.HasMaxLength = true
	p6.MaxLength = tooBig
	ca6, _, ee6, key6 := setupPKI(t, []string{"2001:db8::/32"}, []string{"2001:db8:1::/48"}, false)
	signed6 := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{p6}), ee6, key6)
	if _, err := NewValidator().VerifyROA(signed6, ca6); !errors.Is(err, ErrROAMaxLength) {
		t.Fatalf("expected ErrROAMaxLength for oversized maxLength, got %v", err)
	}
}

func TestValidMaxLength(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)

	p := roaPrefix("10.10.0.0/20")
	p.HasMaxLength = true
	p.MaxLength = 24
	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{p}), ee, eeKey)

	roa, err := NewValidator().VerifyROA(signed, ca)
	if err != nil {
		t.Fatalf("valid maxLength rejected: %v", err)
	}
	if !roa.Prefixes[0].HasMaxLength || roa.Prefixes[0].MaxLength != 24 {
		t.Fatalf("maxLength not preserved: %+v", roa.Prefixes[0])
	}
}

func TestROAPrefixBitStringTrailingOnes(t *testing.T) {
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)

	// 10.10.0.0/12 encoded in 2 bytes, but set a forbidden trailing 1 bit.
	entry := roaIPAddress{
		Address: asn1BitStringWithTrailingBits([]byte{0x0A, 0x0F}, 12),
	}
	raw := routeOriginAttestation{
		Version: 0,
		ASID:    big.NewInt(64500),
		IPAddrBlocks: []roaIPAddrFamily{{
			AddressFamily: []byte{0x00, 0x01},
			Addresses:     []roaIPAddress{entry},
		}},
	}
	content := mustMarshal(t, raw)
	signed := buildCMS(oidROA, content, ee, eeKey)

	if _, err := NewValidator().VerifyROA(signed, ca); err == nil {
		t.Fatal("ROA with non-canonical prefix BIT STRING was accepted")
	}
}

func TestECDSAROAAndManifest(t *testing.T) {
	dir := t.TempDir()
	ca, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, true)
	signedROA := writeROAFile(t, dir, ee, eeKey, []ROAPrefix{roaPrefix("10.10.0.0/16")})

	if _, err := NewValidator().VerifyROA(signedROA, ca); err != nil {
		t.Fatalf("ECDSA ROA rejected: %v", err)
	}

	mft := signedManifest(t, 1, timeNowUTC(), hashEntries(t, dir, "test.roa"), ee, eeKey)
	if _, _, err := NewValidator().VerifyManifest(mft, ca, dir, nil); err != nil {
		t.Fatalf("ECDSA Manifest rejected: %v", err)
	}
}

func TestProperSubsetHelper(t *testing.T) {
	parent := NewIPSet(AFIIPv4)
	child := NewIPSet(AFIIPv4)
	sibling := NewIPSet(AFIIPv4)
	mustAdd(t, parent, "10.0.0.0/8")
	mustAdd(t, child, "10.10.0.0/16")
	mustAdd(t, sibling, "10.0.0.0/8")

	if !child.ProperSubsetOf(parent) {
		t.Fatal("child should be a proper subset of parent")
	}
	if sibling.ProperSubsetOf(parent) {
		t.Fatal("equal sets must not be proper subsets")
	}
	if !sibling.SubsetOf(parent) {
		t.Fatal("equal sets must be subsets")
	}
}

func mustAdd(t *testing.T, set *IPSet, cidr string) {
	t.Helper()
	p := mustPrefix(t, cidr)
	if err := set.AddPrefix(p.Addr().AsSlice(), p.Bits()); err != nil {
		t.Fatalf("add prefix: %v", err)
	}
}

func mustMarshal(t *testing.T, v any) []byte {
	t.Helper()
	b, err := asn1.Marshal(v)
	if err != nil {
		t.Fatalf("marshal: %v", err)
	}
	return b
}

func asn1BitStringWithTrailingBits(body []byte, bitLength int) asn1.BitString {
	return asn1.BitString{Bytes: body, BitLength: bitLength}
}

func TestCertificateChainRejection(t *testing.T) {
	_, _, ee, eeKey := setupPKI(t,
		[]string{"10.0.0.0/8"}, []string{"10.10.0.0/16"}, false)
	otherCA := createCA(rsaKey(), buildIPAddrBlocksExtension("10.0.0.0/8"), 7)

	signed := buildCMS(oidROA, buildROAContent(64500, []ROAPrefix{roaPrefix("10.10.0.0/16")}), ee, eeKey)
	if _, err := NewValidator().VerifyROA(signed, otherCA); !errors.Is(err, ErrUntrustedCA) {
		t.Fatalf("expected ErrUntrustedCA, got %v", err)
	}
}
