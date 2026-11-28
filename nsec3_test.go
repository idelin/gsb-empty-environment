package nsec3

import (
	"bytes"
	"encoding/hex"
	"errors"
	"reflect"
	"sort"
	"strconv"
	"strings"
	"testing"
)

func TestRFC5155HashVectors(t *testing.T) {
	salt, err := hex.DecodeString("aabbccdd")
	if err != nil {
		t.Fatal(err)
	}
	tests := map[string]string{
		"example":     "0P9MHAVEQVM6T7VBL5LOP2U3T2RP3TOM",
		"a.example":   "35MTHGPGCU1QG68FAB165KLNSNK3DPVL",
		"ai.example":  "GJEQE526PLBF1G8MKLP59ENFD789NJGI",
		"ns1.example": "2T7B4G4VSA5SMI47K61MV5BV1A22BOJR",
	}
	for name, want := range tests {
		got, err := HashNameBase32(name, salt, 12)
		if err != nil {
			t.Fatalf("HashNameBase32(%q): %v", name, err)
		}
		if got != want {
			t.Errorf("HashNameBase32(%q) = %s, want %s", name, got, want)
		}
	}
}

func TestCanonicalWireNameAndHashCase(t *testing.T) {
	got, err := CanonicalWireName("ExAmPlE.CoM.")
	if err != nil {
		t.Fatal(err)
	}
	want := []byte{7, 'e', 'x', 'a', 'm', 'p', 'l', 'e', 3, 'c', 'o', 'm', 0}
	if !bytes.Equal(got, want) {
		t.Fatalf("wire = %x, want %x", got, want)
	}

	a, err := HashName("WWW.Example.COM.", []byte{1, 2}, 3)
	if err != nil {
		t.Fatal(err)
	}
	b, err := HashName("www.example.com", []byte{1, 2}, 3)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(a, b) {
		t.Fatal("hash is case sensitive")
	}

	escaped, err := CanonicalWireName(`\065.example`)
	if err != nil {
		t.Fatal(err)
	}
	if escaped[1] != 'a' {
		t.Fatalf("escaped upper-case octet was not lower-cased: %x", escaped)
	}

	if got, err := CanonicalName("."); err != nil || got != "." {
		t.Fatalf("root canonical name = %q, %v", got, err)
	}
	if _, err := CanonicalWireName(strings.Repeat("a", 64) + ".example"); !errors.Is(err, ErrInvalidName) {
		t.Fatalf("long label error = %v", err)
	}
	if _, err := CanonicalWireName("a..example"); !errors.Is(err, ErrInvalidName) {
		t.Fatalf("empty label error = %v", err)
	}
}

func TestBase32Hex(t *testing.T) {
	salt := []byte{0xaa, 0xbb, 0xcc, 0xdd}
	hash, err := HashName("example", salt, 12)
	if err != nil {
		t.Fatal(err)
	}
	label, err := HashNameBase32("example", salt, 12)
	if err != nil {
		t.Fatal(err)
	}
	if got := Base32HexEncode(hash); got != label {
		t.Fatalf("encode = %q, want %q", got, label)
	}
	decoded, err := Base32HexDecode(label)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(decoded, hash) {
		t.Fatalf("decode = %x, want %x", decoded, hash)
	}
	lower, err := Base32HexDecode(strings.ToLower(label))
	if err != nil || !bytes.Equal(lower, hash) {
		t.Fatalf("lowercase decode = %x, %v", lower, err)
	}
	if _, err := Base32HexDecode("W"); !errors.Is(err, ErrInvalidBase32Hex) {
		t.Fatalf("invalid alphabet error = %v", err)
	}
	if _, err := Base32HexDecode("ABCDEFG="); !errors.Is(err, ErrInvalidBase32Hex) {
		t.Fatalf("padding error = %v", err)
	}

	for length := 0; length <= 64; length++ {
		input := make([]byte, length)
		for i := range input {
			input[i] = byte((i*37 + length*11) & 0xff)
		}
		encoded := Base32HexEncode(input)
		decoded, err := Base32HexDecode(encoded)
		if err != nil {
			t.Fatalf("round trip length %d: %v", length, err)
		}
		if !bytes.Equal(decoded, input) {
			t.Fatalf("round trip length %d: %x != %x", length, decoded, input)
		}
	}
}

func TestTypeBitmapCrossWindow(t *testing.T) {
	types := []uint16{1, 2, 256, 257, 512, 65535}
	encoded, err := EncodeTypeBitmap(types)
	if err != nil {
		t.Fatal(err)
	}
	want := []byte{
		0, 1, 0x60,
		1, 1, 0xc0,
		2, 1, 0x80,
		255, 32,
	}
	want = append(want, make([]byte, 31)...)
	want = append(want, 1)
	if !bytes.Equal(encoded, want) {
		t.Fatalf("encoded bitmap:\n got %x\nwant %x", encoded, want)
	}
	decoded, err := ParseTypeBitmap(encoded)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual([]uint16(decoded), types) {
		t.Fatalf("decoded = %v, want %v", decoded, types)
	}

	unsorted := NewTypeBitmap(65535, 257, 1, 256, 2, 512, 1)
	if !reflect.DeepEqual([]uint16(unsorted), types) {
		t.Fatalf("normalized = %v, want %v", unsorted, types)
	}

	bad := [][]byte{
		{0},
		{0, 0},
		{0, 33},
		{0, 2, 0x80, 0},
		{0, 1, 0x80, 0, 1, 0x40},
		{1, 1, 0x80, 0, 1, 0x40},
		{0, 2, 0x80},
	}
	for _, data := range bad {
		if _, err := ParseTypeBitmap(data); !errors.Is(err, ErrMalformedTypeBitmap) {
			t.Errorf("ParseTypeBitmap(%x) error = %v, want malformed", data, err)
		}
	}

	if name := TypeName(TypeHTTPS); name != "HTTPS" {
		t.Errorf("TypeName(HTTPS) = %q", name)
	}
	if value, err := ParseType("TYPE65535"); err != nil || value != 65535 {
		t.Errorf("ParseType(TYPE65535) = %d, %v", value, err)
	}

	allWindows := make([]uint16, 256)
	for i := range allWindows {
		allWindows[i] = uint16(i * 256)
	}
	encodedAll, err := EncodeTypeBitmap(allWindows)
	if err != nil {
		t.Fatal(err)
	}
	if len(encodedAll) != 256*3 {
		t.Fatalf("256-window encoding length = %d, want 768", len(encodedAll))
	}
	decodedAll, err := ParseTypeBitmap(encodedAll)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual([]uint16(decodedAll), allWindows) {
		t.Fatal("256-window bitmap did not round trip")
	}
}

func TestHashIterationLimit(t *testing.T) {
	if _, err := HashName("example", nil, DefaultMaxIterations+1); !errors.Is(err, ErrIterationsTooHigh) {
		t.Fatalf("iteration limit error = %v", err)
	}
	if _, err := HashNameWithLimit("example", nil, DefaultMaxIterations+1, DefaultMaxIterations+1); err != nil {
		t.Fatalf("custom iteration limit: %v", err)
	}
	if _, err := IHChecked(nil, []byte{0}, DefaultMaxIterations+1, DefaultMaxIterations); !errors.Is(err, ErrIterationsTooHigh) {
		t.Fatalf("IHChecked limit error = %v", err)
	}
}

func TestBuildZoneAddsENTsAndClosesRing(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS, TypeDNSKEY, TypeNSEC3PARAM}},
		{Name: "www.example", Types: []uint16{TypeA, TypeAAAA}},
		{Name: "a.b.example", Types: []uint16{TypeA}},
		{Name: "*.example", Types: []uint16{TypeA}},
		{Name: "c.d.e.example", Types: []uint16{TypeTXT}},
	})

	for _, name := range []string{"example", "www.example", "a.b.example", "b.example", "*.example", "c.d.e.example", "d.e.example", "e.example"} {
		if _, ok := zone.RecordForName(name); !ok {
			t.Errorf("missing NSEC3 record for %s", name)
		}
	}
	if len(zone.Records) != 8 {
		t.Fatalf("record count = %d, want 8", len(zone.Records))
	}
	if types, ok := zone.NodeTypes("b.example"); !ok || len(types) != 0 {
		t.Fatalf("b.example types = %v, %v", types, ok)
	}
	if types, ok := zone.NodeTypes("www.example"); !ok || !types.Has(TypeA) || !types.Has(TypeAAAA) || types.Has(TypeNSEC3) {
		t.Fatalf("www.example types = %v, %v", types, ok)
	}

	for i, record := range zone.Records {
		next := zone.Records[(i+1)%len(zone.Records)]
		if !bytes.Equal(record.NextHash, next.OwnerHash) {
			t.Fatalf("record %d does not link to next", i)
		}
		if len(record.OwnerHash) != 20 || len(record.NextHash) != 20 {
			t.Fatalf("record %d hash length", i)
		}
	}
	if !bytes.Equal(zone.Records[len(zone.Records)-1].NextHash, zone.Records[0].OwnerHash) {
		t.Fatal("last record does not wrap to first")
	}
}

func TestHashRingWrapCoverage(t *testing.T) {
	last := NSEC3Record{OwnerHash: []byte{0x80}, NextHash: []byte{0x10}}
	if !CoversHash(last, []byte{0x90}) {
		t.Fatal("high side of wrapping interval not covered")
	}
	if !CoversHash(last, []byte{0x05}) {
		t.Fatal("low side of wrapping interval not covered")
	}
	if CoversHash(last, []byte{0x40}) {
		t.Fatal("gap outside wrapping interval was covered")
	}
	if CoversHash(last, []byte{0x80}) {
		t.Fatal("owner hash treated as covered")
	}

	single := NSEC3Record{OwnerHash: []byte{0x50}, NextHash: []byte{0x50}}
	if CoversHash(single, []byte{0x50}) {
		t.Fatal("single-record ring covered its own owner")
	}
	if !CoversHash(single, []byte{0x00}) || !CoversHash(single, []byte{0xff}) {
		t.Fatal("single-record ring did not cover all other hashes")
	}
}

func TestNXDOMAINProofAndWildcardRejection(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "a.b.example", Types: []uint16{TypeA}},
	})
	proof, err := zone.VerifyNXDOMAIN("missing.example")
	if err != nil {
		t.Fatalf("VerifyNXDOMAIN: %v", err)
	}
	if proof.ClosestEncloser != "example" || proof.NextCloser != "missing.example" || proof.Wildcard != "*.example" {
		t.Fatalf("unexpected proof: %+v", proof)
	}
	if proof.ClosestEncloserRecord == nil || proof.NextCloserCover == nil || proof.WildcardCover == nil {
		t.Fatal("missing proof evidence")
	}
	if _, err := zone.VerifyNXDOMAIN("a.b.example"); err == nil {
		t.Fatal("existing name accepted as NXDOMAIN")
	}

	wildcardZone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "*.example", Types: []uint16{TypeA}},
	})
	if _, err := wildcardZone.VerifyNXDOMAIN("foo.example"); err == nil {
		t.Fatal("NXDOMAIN accepted even though a matching wildcard exists")
	}

	// Removing the next-closer covering RR from a response must prevent a
	// wildcard-expanded answer from being forged.
	wildcardProof, err := wildcardZone.VerifyWildcardAnswer("foo.example", TypeA)
	if err != nil {
		t.Fatalf("VerifyWildcardAnswer: %v", err)
	}
	var minimal []NSEC3Record
	for _, record := range wildcardZone.Records {
		if !bytes.Equal(record.OwnerHash, wildcardProof.NextCloserCover.OwnerHash) {
			minimal = append(minimal, record.Clone())
		}
	}
	verifier, err := NewVerifier("example", wildcardZone.Params, minimal)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := verifier.VerifyWildcardAnswer("foo.example", TypeA); err == nil {
		t.Fatal("wildcard answer accepted without next-closer coverage")
	}
}

func TestWildcardAnswerAndNODATA(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "*.example", Types: []uint16{TypeA}},
		{Name: "*.sub.example", Types: []uint16{TypeAAAA}},
	})

	answer, err := zone.VerifyWildcardAnswer("foo.example", TypeA)
	if err != nil {
		t.Fatalf("wildcard A answer: %v", err)
	}
	if answer.Wildcard != "*.example" || answer.NextCloser != "foo.example" {
		t.Fatalf("unexpected wildcard answer proof: %+v", answer)
	}
	if _, err := zone.VerifyWildcardNODATA("foo.example", TypeA); err == nil {
		t.Fatal("wildcard NODATA accepted for an existing wildcard type")
	}
	if _, err := zone.VerifyWildcardNODATA("foo.example", TypeAAAA); err != nil {
		t.Fatalf("wildcard NODATA: %v", err)
	}
	if _, err := zone.VerifyWildcardAnswer("foo.example", TypeAAAA); err == nil {
		t.Fatal("wildcard answer accepted for missing type")
	}
	if _, err := zone.VerifyWildcardAnswer("www.example", TypeA); err == nil {
		t.Fatal("wildcard answer accepted for an existing more-specific name")
	}
	if _, err := zone.VerifyWildcardAnswer("a.b.sub.example", TypeAAAA); err != nil {
		t.Fatalf("multi-label wildcard expansion: %v", err)
	}

	var minimalProof *WildcardProof
	for i := 0; i < 100; i++ {
		qname := "minimal" + strconv.Itoa(i) + ".example"
		proof, err := zone.VerifyWildcardAnswer(qname, TypeA)
		if err != nil {
			continue
		}
		if !bytes.Equal(proof.NextCloserCover.OwnerHash, proof.WildcardRecord.OwnerHash) {
			minimalProof = proof
			break
		}
	}
	if minimalProof == nil {
		t.Fatal("could not find a next-closer cover distinct from the wildcard NSEC3")
	}
	// RFC 5155 §8.7 only requires the closest encloser and next-closer cover;
	// wildcard existence is authenticated by the wildcard RRset's RRSIG.
	minimalVerifier, err := NewVerifier("example", zone.Params, []NSEC3Record{
		minimalProof.ClosestEncloserRecord.Clone(),
		minimalProof.NextCloserCover.Clone(),
	})
	if err != nil {
		t.Fatal(err)
	}
	minimal, err := minimalVerifier.VerifyWildcardAnswer(minimalProof.QName, TypeA)
	if err != nil {
		t.Fatalf("RFC 8.7 next-closer-only wildcard proof: %v", err)
	}
	if minimal.WildcardRecord != nil {
		t.Fatal("minimal wildcard proof unexpectedly required the wildcard NSEC3")
	}
}

func TestNODATAExactAndReferralBoundary(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "alias.example", Types: []uint16{TypeCNAME}},
		{Name: "a.b.example", Types: []uint16{TypeA}},
		{Name: "child.example", Types: []uint16{TypeNS}},
	})

	proof, err := zone.VerifyNODATA("www.example", TypeAAAA)
	if err != nil {
		t.Fatalf("exact NODATA: %v", err)
	}
	if proof.Record == nil || proof.OptOut {
		t.Fatalf("unexpected NODATA proof: %+v", proof)
	}
	if _, err := zone.VerifyNODATA("www.example", TypeA); !errors.Is(err, ErrPositiveAnswer) {
		t.Fatalf("existing type error = %v", err)
	}
	if _, err := zone.VerifyNODATA("alias.example", TypeA); !errors.Is(err, ErrPositiveAnswer) {
		t.Fatalf("CNAME error = %v", err)
	}
	if _, err := zone.VerifyNODATA("b.example", TypeA); err != nil {
		t.Fatalf("ENT NODATA: %v", err)
	}
	if _, err := zone.VerifyNODATA("child.example", TypeA); !errors.Is(err, ErrReferral) {
		t.Fatalf("delegation NODATA error = %v", err)
	}
	if _, err := zone.VerifyNODATA("child.example", TypeDS); err != nil {
		t.Fatalf("insecure delegation DS NODATA: %v", err)
	}
}

func TestOptOutOmitsUnsignedDelegationAndPureENTs(t *testing.T) {
	zone := mustBuildZone(t, true, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "secure.example", Types: []uint16{TypeNS, TypeDS}},
		{Name: "insecure.example", Types: []uint16{TypeNS}},
		{Name: "x.y.example", Types: []uint16{TypeNS}},
		{Name: "z.y.example", Types: []uint16{TypeA}},
		{Name: "deep.insecure.example", Types: []uint16{TypeNS}},
		{Name: "ignored.deep.insecure.example", Types: []uint16{TypeA}},
	})

	if _, ok := zone.RecordForName("x.y.example"); ok {
		t.Fatal("unsigned delegation included in Opt-Out chain")
	}
	if _, ok := zone.RecordForName("deep.insecure.example"); ok {
		t.Fatal("nested delegation below an unsigned delegation included")
	}
	if _, ok := zone.RecordForName("ignored.deep.insecure.example"); ok {
		t.Fatal("glue below unsigned delegation included")
	}
	if _, ok := zone.RecordForName("secure.example"); !ok {
		t.Fatal("secure delegation omitted")
	}
	// y.example is an ENT shared by an unsigned delegation and authoritative
	// data, so it must remain in the chain.
	if _, ok := zone.RecordForName("y.example"); !ok {
		t.Fatal("shared empty non-terminal omitted")
	}
	if _, ok := zone.RecordForName("z.y.example"); !ok {
		t.Fatal("authoritative name below shared ENT omitted")
	}

	for _, record := range zone.Records {
		if !record.OptOut() {
			t.Fatalf("record %s does not have Opt-Out set", record.OwnerLabel())
		}
	}

	proof, err := zone.VerifyNODATA("x.y.example", TypeDS)
	if err != nil {
		t.Fatalf("Opt-Out NODATA: %v", err)
	}
	if !proof.OptOut || proof.Cover == nil || !proof.Cover.OptOut() {
		t.Fatalf("unexpected Opt-Out proof: %+v", proof)
	}
	if _, err := zone.VerifyNXDOMAIN("x.y.example"); err == nil {
		t.Fatal("NXDOMAIN accepted for an unsigned delegation")
	}
	if _, err := zone.VerifyNODATA("not-there.example", TypeA); err == nil {
		t.Fatal("ordinary missing name accepted as Opt-Out NODATA")
	}
}

func TestOptOutOmitsPureDelegationDerivedENT(t *testing.T) {
	zone := mustBuildZone(t, true, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "x.y.z.example", Types: []uint16{TypeNS}},
		{Name: "y.z.example", IsENT: true},
		{Name: "z.example", IsENT: true},
	})
	for _, name := range []string{"x.y.z.example", "y.z.example", "z.example"} {
		if _, ok := zone.RecordForName(name); ok {
			t.Errorf("pure unsigned-delegation-derived name %s was included", name)
		}
	}
	got := append([]string(nil), zone.Omitted...)
	sort.Strings(got)
	want := []string{"x.y.z.example", "y.z.example", "z.example"}
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("omitted = %v, want %v", got, want)
	}
}

func TestNSEC3RDataRoundTrip(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS, TypeDNSKEY}},
		{Name: "www.example", Types: []uint16{TypeA, TypeAAAA}},
	})
	record := zone.Records[0]
	rdata, err := record.MarshalRData()
	if err != nil {
		t.Fatal(err)
	}
	parsed, err := ParseNSEC3RData(rdata)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(parsed.NextHash, record.NextHash) ||
		parsed.Flags != record.Flags ||
		parsed.Iterations != record.Iterations ||
		!bytes.Equal(parsed.Salt, record.Salt) ||
		!reflect.DeepEqual([]uint16(parsed.Types), []uint16(record.Types)) {
		t.Fatalf("round trip mismatch:\n got %+v\nwant %+v", parsed, record)
	}

	owner, err := record.OwnerName("example")
	if err != nil {
		t.Fatal(err)
	}
	withOwner, err := ParseNSEC3RR(owner, rdata)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(withOwner.OwnerHash, record.OwnerHash) {
		t.Fatal("owner hash mismatch")
	}

	paramsData, err := MarshalNSEC3PARAM(zone.Params)
	if err != nil {
		t.Fatal(err)
	}
	params, err := ParseNSEC3PARAM(paramsData)
	if err != nil {
		t.Fatal(err)
	}
	if !params.Equal(zone.Params) {
		t.Fatalf("NSEC3PARAM round trip = %+v, want %+v", params, zone.Params)
	}

	badAlg := append([]byte(nil), rdata...)
	badAlg[0] = 2
	if _, err := ParseNSEC3RData(badAlg); !errors.Is(err, ErrUnsupportedAlgorithm) {
		t.Fatalf("bad algorithm error = %v", err)
	}
	badFlags := append([]byte(nil), rdata...)
	badFlags[1] = 0x80
	if _, err := ParseNSEC3RData(badFlags); !errors.Is(err, ErrInvalidNSEC3) {
		t.Fatalf("bad flags error = %v", err)
	}
	short := rdata[:5]
	if _, err := ParseNSEC3RData(short); err == nil {
		t.Fatal("truncated RDATA accepted")
	}
}

func TestOptOutNODATAMatchesCoveringRecord(t *testing.T) {
	zone := mustBuildZone(t, true, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "child.example", Types: []uint16{TypeNS}},
	})
	hash, err := zone.HashName("child.example")
	if err != nil {
		t.Fatal(err)
	}
	cover := (*NSEC3Record)(nil)
	for i := range zone.Records {
		if CoversHash(zone.Records[i], hash) {
			cover = &zone.Records[i]
			break
		}
	}
	if cover == nil {
		t.Fatal("no covering record")
	}
	proof, err := zone.VerifyNODATA("child.example", TypeDS)
	if err != nil {
		t.Fatal(err)
	}
	if proof.Cover == nil || !bytes.Equal(proof.Cover.OwnerHash, cover.OwnerHash) {
		t.Fatal("proof did not use the actual covering record")
	}
}

func TestVerifyDenialClassification(t *testing.T) {
	zone := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "*.example", Types: []uint16{TypeA}},
	})
	tests := []struct {
		name  string
		qtype uint16
		kind  DenialKind
	}{
		{"www.example", TypeAAAA, DenialNODATA},
		{"foo.example", TypeA, DenialWildcardAnswer},
		{"foo.example", TypeAAAA, DenialWildcardNODATA},
	}
	for _, test := range tests {
		proof, err := zone.VerifyDenial(test.name, test.qtype)
		if err != nil {
			t.Errorf("VerifyDenial(%s, %s): %v", test.name, TypeName(test.qtype), err)
			continue
		}
		if proof.Kind != test.kind {
			t.Errorf("VerifyDenial(%s, %s) kind = %s, want %s", test.name, TypeName(test.qtype), proof.Kind, test.kind)
		}
	}

	noWildcard := mustBuildZone(t, false, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
	})
	proof, err := noWildcard.VerifyDenial("foo.example", TypeA)
	if err != nil {
		t.Fatalf("NXDOMAIN classification: %v", err)
	}
	if proof.Kind != DenialNXDOMAIN || proof.NXDOMAIN == nil {
		t.Fatalf("unexpected denial proof: %+v", proof)
	}
}

func TestConvenienceAPIsAndRootZone(t *testing.T) {
	root, err := BuildZone(".", []RRset{
		{Name: ".", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.", Types: []uint16{TypeA}},
	}, NSEC3Params{Salt: nil, Iterations: 0})
	if err != nil {
		t.Fatalf("root zone build: %v", err)
	}
	proof, err := root.VerifyNXDOMAIN("missing.")
	if err != nil {
		t.Fatalf("root NXDOMAIN: %v", err)
	}
	if proof.ClosestEncloser != "." || proof.Wildcard != "*" {
		t.Fatalf("unexpected root proof: %+v", proof)
	}

	mapped, err := BuildZoneFromMap("example", map[string][]uint16{
		"example":     {TypeSOA, TypeNS},
		"www.example": {TypeA},
		"*.example":   {TypeA},
	}, NSEC3Params{Salt: []byte{1}, Iterations: 1})
	if err != nil {
		t.Fatalf("BuildZoneFromMap: %v", err)
	}
	if _, ok := mapped.RecordForName("www.example"); !ok {
		t.Fatal("map-built zone missing www")
	}
	closest, err := mapped.NewVerifier()
	if err != nil {
		t.Fatal(err)
	}
	ce, _, err := closest.FindClosestEncloser("a.www.example")
	if err != nil || ce != "www.example" {
		t.Fatalf("FindClosestEncloser = %q, %v", ce, err)
	}
	if _, err := closest.VerifyWildcardExpansion("foo.example"); err != nil {
		t.Fatalf("VerifyWildcardExpansion: %v", err)
	}

	fluent, err := NewZoneBuilder("example", []byte{2}, 2).
		SetOptOut(true).
		SetMaxIterations(4).
		Add("example", TypeSOA, TypeNS).
		AddTypeNames("www.example", "A", "AAAA").
		AddENT("ent.example").
		Build()
	if err != nil {
		t.Fatalf("ZoneBuilder: %v", err)
	}
	if _, ok := fluent.RecordForName("ent.example"); !ok {
		t.Fatal("explicit ENT missing from builder zone")
	}
	if next, err := NextCloserName("a.b.example", "example"); err != nil || next != "b.example" {
		t.Fatalf("NextCloserName = %q, %v", next, err)
	}
	if wildcard, err := WildcardName("example"); err != nil || wildcard != "*.example" {
		t.Fatalf("WildcardName = %q, %v", wildcard, err)
	}

	record := fluent.Records[0]
	if NSEC3Covers(record, record.NextHash) {
		t.Fatal("next owner hash must not be covered")
	}
	if _, err := NewVerifierFromZone(fluent); err != nil {
		t.Fatalf("NewVerifierFromZone: %v", err)
	}
}

func TestOptOutNODATAExplicitAPI(t *testing.T) {
	zone := mustBuildZone(t, true, []RRset{
		{Name: "example", Types: []uint16{TypeSOA, TypeNS}},
		{Name: "www.example", Types: []uint16{TypeA}},
		{Name: "child.example", Types: []uint16{TypeNS}},
	})
	verifier, err := zone.NewVerifier()
	if err != nil {
		t.Fatal(err)
	}
	proof, err := verifier.VerifyOptOutNODATA("child.example", TypeA)
	if err != nil {
		t.Fatalf("VerifyOptOutNODATA: %v", err)
	}
	if !proof.OptOut || proof.Cover == nil {
		t.Fatalf("unexpected proof: %+v", proof)
	}
}

func mustBuildZone(t *testing.T, optOut bool, rrsets []RRset) *Zone {
	t.Helper()
	zone, err := BuildZone("example", rrsets, NSEC3Params{Salt: []byte{0xaa, 0xbb}, Iterations: 5}, optOut)
	if err != nil {
		t.Fatalf("BuildZone: %v", err)
	}
	return zone
}
