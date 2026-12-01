package dnssec

import (
	"bytes"
	"errors"
	"testing"
)

func TestRFC1982SerialTimeWrap(t *testing.T) {
	tests := []struct {
		name      string
		i, e, now uint32
		want      bool
	}{
		{name: "ordinary interval", i: 100, e: 200, now: 150, want: true},
		{name: "ordinary before", i: 100, e: 200, now: 99, want: false},
		{name: "ordinary after", i: 100, e: 200, now: 201, want: false},
		{name: "wrapped interval at zero", i: 0xfffffff0, e: 0x00000010, now: 0x00000000, want: true},
		{name: "wrapped interval at inception", i: 0xfffffff0, e: 0x00000010, now: 0xfffffff0, want: true},
		{name: "wrapped interval at expiration", i: 0xfffffff0, e: 0x00000010, now: 0x00000010, want: true},
		{name: "before wrapped inception", i: 0xfffffff0, e: 0x00000010, now: 0xffffff00, want: false},
		{name: "after wrapped expiration", i: 0xfffffff0, e: 0x00000010, now: 0x00000020, want: false},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := RRSIGTimeValid(tt.i, tt.e, tt.now); got != tt.want {
				t.Fatalf("RRSIGTimeValid([%#x,%#x], now=%#x) = %v, want %v", tt.i, tt.e, tt.now, got, tt.want)
			}
		})
	}
}

func TestCanonicalRDataLowercasesNames(t *testing.T) {
	upperTarget := []byte{
		4, 'M', 'A', 'I', 'L',
		7, 'E', 'X', 'A', 'M', 'P', 'L', 'E',
		0,
	}
	wantLower := []byte{
		4, 'm', 'a', 'i', 'l',
		7, 'e', 'x', 'a', 'm', 'p', 'l', 'e',
		0,
	}
	got, err := CanonicalRData(nil, &RR{Type: TypeCNAME, RData: upperTarget})
	if err != nil {
		t.Fatalf("CanonicalRData CNAME: %v", err)
	}
	if !bytes.Equal(got, wantLower) {
		t.Fatalf("canonical CNAME = %x, want %x", got, wantLower)
	}

	mxRData := append([]byte{0, 10}, upperTarget...)
	gotMX, err := CanonicalRData(nil, &RR{Type: TypeMX, RData: mxRData})
	if err != nil {
		t.Fatalf("CanonicalRData MX: %v", err)
	}
	if !bytes.Equal(gotMX, append([]byte{0, 10}, wantLower...)) {
		t.Fatalf("canonical MX = %x", gotMX)
	}
}

func TestCanonicalRRsetSortsByNormalizedRData(t *testing.T) {
	owner := mustEncodeTest(t, "mx.example.")
	first := mustEncodeTest(t, "aaa.example.")
	last := []byte{
		3, 'Z', 'Z', 'Z',
		7, 'E', 'X', 'A', 'M', 'P', 'L', 'E',
		0,
	}

	zetaRR := &RR{
		NameWire: owner, Type: TypeMX, Class: ClassIN, TTL: 300,
		RData: append([]byte{0, 10}, last...),
	}
	alphaRR := &RR{
		NameWire: owner, Type: TypeMX, Class: ClassIN, TTL: 300,
		RData: append([]byte{0, 10}, first...),
	}
	rrsigRR := &RR{NameWire: owner, Class: ClassIN}
	sig := &RRSIG{
		TypeCovered: TypeMX, Algorithm: AlgED25519, Labels: 2,
		OriginalTTL: 300, KeyTag: 1, SignerWire: mustEncodeTest(t, "example."),
	}
	input, signedOwner, wildcard, err := BuildSignatureInput(nil, rrsigRR, sig, []*RR{zetaRR, alphaRR})
	if err != nil {
		t.Fatalf("BuildSignatureInput: %v", err)
	}
	if wildcard || !bytes.Equal(signedOwner, owner) {
		t.Fatalf("unexpected signed owner=%x wildcard=%v", signedOwner, wildcard)
	}
	firstIndex := bytes.Index(input, first)
	lastLower := CanonicalNameWire(last)
	lastIndex := bytes.Index(input, lastLower)
	if firstIndex < 0 || lastIndex < 0 || firstIndex >= lastIndex {
		t.Fatalf("RRset order wrong: aaa at %d, zzz at %d", firstIndex, lastIndex)
	}
}

func TestSignedOwnerLabelsAndWildcardMatch(t *testing.T) {
	zone := mustEncodeTest(t, "example.")
	exact := mustEncodeTest(t, "www.example.")
	expanded := mustEncodeTest(t, "a.b.example.")
	wildcard := mustEncodeTest(t, "*.b.example.")

	owner, wildcardFlag, err := SignedOwner(exact, 2)
	if err != nil || wildcardFlag || !bytes.Equal(owner, exact) {
		t.Fatalf("exact reconstruction: owner=%x wildcard=%v err=%v", owner, wildcardFlag, err)
	}

	owner, wildcardFlag, err = SignedOwner(expanded, 2)
	if err != nil || !wildcardFlag || !bytes.Equal(owner, wildcard) {
		t.Fatalf("expanded reconstruction: owner=%x wildcard=%v err=%v", owner, wildcardFlag, err)
	}
	if !WildcardMatchesQuery(owner, expanded) {
		t.Fatal("reconstructed wildcard should match expanded query")
	}
	if WildcardMatchesQuery(wildcard, mustEncodeTest(t, "a.example.")) {
		t.Fatal("*.b.example must not match a.example")
	}
	if !NameInZone(owner, zone) {
		t.Fatal("wildcard owner should be within signer zone")
	}

	literalWildcard := mustEncodeTest(t, "*.example.")
	owner, wildcardFlag, err = SignedOwner(literalWildcard, 1)
	if err != nil || !wildcardFlag || !bytes.Equal(owner, literalWildcard) {
		t.Fatalf("literal wildcard reconstruction: owner=%x wildcard=%v err=%v", owner, wildcardFlag, err)
	}
	if _, _, err = SignedOwner(exact, 9); !errors.Is(err, ErrLabels) {
		t.Fatalf("invalid Labels error = %v, want ErrLabels", err)
	}
}

func TestOriginalTTLCheckModes(t *testing.T) {
	sig := &RRSIG{OriginalTTL: 300}
	rr := &RR{TTL: 300}
	if err := CheckOriginalTTL(sig, []*RR{rr}, true); err != nil {
		t.Fatalf("strict equal TTL: %v", err)
	}
	rr.TTL = 120
	if err := CheckOriginalTTL(sig, []*RR{rr}, true); !errors.Is(err, ErrTTL) {
		t.Fatalf("strict decremented TTL error = %v, want ErrTTL", err)
	}
	if err := CheckOriginalTTL(sig, []*RR{rr}, false); err != nil {
		t.Fatalf("cache-tolerant decremented TTL: %v", err)
	}
	rr.TTL = 301
	if err := CheckOriginalTTL(sig, []*RR{rr}, false); !errors.Is(err, ErrTTL) {
		t.Fatalf("greater received TTL error = %v, want ErrTTL", err)
	}
}
