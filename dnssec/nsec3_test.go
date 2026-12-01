package dnssec

import (
	"bytes"
	"crypto/sha1"
	"errors"
	"math/big"
	"testing"
)

func TestNSEC3HashDefinitionAndIterationLimit(t *testing.T) {
	name := mustEncodeTest(t, "example.")
	salt := []byte("salt")
	canonical := CanonicalNameWire(name)

	initial := sha1.Sum(append(append([]byte(nil), canonical...), salt...))
	gotZero, err := NSEC3Hash(name, 0, salt, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(gotZero, initial[:]) {
		t.Fatal("zero iterations must equal SHA-1(name || salt)")
	}

	expected := append([]byte(nil), initial[:]...)
	for round := 0; round < 2; round++ {
		sum := sha1.Sum(append(append([]byte(nil), expected...), salt...))
		expected = sum[:]
	}
	gotTwo, err := NSEC3Hash(name, 2, salt, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(gotTwo, expected) {
		t.Fatal("two additional iterations do not match RFC 5155 construction")
	}

	if _, err := NSEC3Hash(name, 101, nil, 100); !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("101 iterations with limit 100: %v", err)
	}
	if _, err := NSEC3Hash(name, 100, nil, 0); err != nil {
		t.Fatalf("default limit should allow 100: %v", err)
	}
	if _, err := NSEC3Hash(name, 101, nil, 0); !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("default limit should reject 101: %v", err)
	}
	if _, err := NSEC3Hash(name, 6, nil, 5); !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("custom limit 5 should reject 6: %v", err)
	}
}

func TestNSEC3IntervalContainsRingWraparound(t *testing.T) {
	tests := []struct {
		name        string
		owner, next []byte
		target      []byte
		want        bool
	}{
		{
			name:   "normal gap contains",
			owner:  []byte{0x10, 0x00},
			next:   []byte{0x90, 0x00},
			target: []byte{0x50, 0x00},
			want:   true,
		},
		{
			name:   "normal gap excludes owner endpoint",
			owner:  []byte{0x10, 0x00},
			next:   []byte{0x90, 0x00},
			target: []byte{0x10, 0x00},
			want:   false,
		},
		{
			name:   "normal gap excludes next endpoint",
			owner:  []byte{0x10, 0x00},
			next:   []byte{0x90, 0x00},
			target: []byte{0x90, 0x00},
			want:   false,
		},
		{
			name:   "normal gap outside",
			owner:  []byte{0x10, 0x00},
			next:   []byte{0x90, 0x00},
			target: []byte{0xa0, 0x00},
			want:   false,
		},
		{
			name:   "wrapping gap covers low target",
			owner:  []byte{0xff, 0x00},
			next:   []byte{0x00, 0x10},
			target: []byte{0x00, 0x05},
			want:   true,
		},
		{
			name:   "wrapping gap covers high target",
			owner:  []byte{0xff, 0x00},
			next:   []byte{0x00, 0x10},
			target: []byte{0xff, 0x05},
			want:   true,
		},
		{
			name:   "wrapping gap excludes middle",
			owner:  []byte{0xff, 0x00},
			next:   []byte{0x00, 0x10},
			target: []byte{0x80, 0x00},
			want:   false,
		},
		{
			name:   "single record ring covers other hash",
			owner:  []byte{0x12, 0x34},
			next:   []byte{0x12, 0x34},
			target: []byte{0x56, 0x78},
			want:   true,
		},
		{
			name:   "single record ring excludes owner",
			owner:  []byte{0x12, 0x34},
			next:   []byte{0x12, 0x34},
			target: []byte{0x12, 0x34},
			want:   false,
		},
	}
	for _, tt := range tests {
		t.Run(tt.name, func(t *testing.T) {
			if got := NSEC3IntervalContains(tt.owner, tt.next, tt.target); got != tt.want {
				t.Fatalf("Contains = %v, want %v", got, tt.want)
			}
		})
	}
}

func TestParseNSEC3WireOwnerBase32AndBitmap(t *testing.T) {
	zone := mustEncodeTest(t, "example.")
	hashValue := bytes.Repeat([]byte{0x42}, sha1.Size)
	salt := []byte{0xde, 0xad}
	bitmap := encodeTypeBitmap(TypeA, TypeNS, TypeRRSIG)
	rd := nsec3RData(salt, hashValue, 3, bitmap)
	owner := nsec3OwnerWire(zone, hashValue)
	record, err := ParseNSEC3(&RR{NameWire: owner, Type: TypeNSEC3, RData: rd})
	if err != nil {
		t.Fatalf("ParseNSEC3: %v", err)
	}
	if record.Iterations != 3 || !bytes.Equal(record.Salt, salt) || !bytes.Equal(record.NextHash, hashValue) {
		t.Fatalf("unexpected NSEC3 parameters: %+v", record)
	}
	if !bytes.Equal(record.OwnerHash, hashValue) || !bytes.Equal(record.ZoneWire, zone) {
		t.Fatalf("owner hash/zone decode failed: owner=%x zone=%x", record.OwnerHash, record.ZoneWire)
	}
	if !record.TypeBitmap.Contains(TypeA) || !record.TypeBitmap.Contains(TypeNS) {
		t.Fatal("bitmap lookup failed")
	}
	if record.TypeBitmap.Contains(TypeCNAME) {
		t.Fatal("CNAME should not be set in test bitmap")
	}
}

func TestVerifyNXDOMAINProofWithRingIntervals(t *testing.T) {
	zone := mustEncodeTest(t, "example.")
	qname := mustEncodeTest(t, "missing.example.")
	wildcard := mustEncodeTest(t, "*.example.")
	salt := []byte("deadbeef")
	const iterations uint16 = 0

	ceHash := mustNSEC3Hash(t, zone, iterations, salt)
	qHash := mustNSEC3Hash(t, qname, iterations, salt)
	wildcardHash := mustNSEC3Hash(t, wildcard, iterations, salt)
	bitmap := encodeTypeBitmap(TypeSOA, TypeNS, TypeDNSKEY, TypeRRSIG, TypeNSEC3PARAM)

	ceRecord := syntheticNSEC3Record(t, ceHash, incrementHash(ceHash, 1), iterations, salt, bitmap, zone)
	nextRecord := syntheticNSEC3Record(t, aroundHash(qHash).owner, aroundHash(qHash).next, iterations, salt, bitmap, zone)
	wildcardRecord := syntheticNSEC3Record(t, aroundHash(wildcardHash).owner, aroundHash(wildcardHash).next, iterations, salt, bitmap, zone)
	records := []*NSEC3Record{ceRecord, nextRecord, wildcardRecord}

	proof, err := VerifyNXDOMAINProof(qname, zone, records, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatalf("VerifyNXDOMAINProof: %v", err)
	}
	if !bytes.Equal(proof.ClosestEncloser, zone) ||
		!bytes.Equal(proof.NextCloser, qname) ||
		!bytes.Equal(proof.Wildcard, wildcard) {
		t.Fatalf("proof names wrong: ce=%x next=%x wc=%x", proof.ClosestEncloser, proof.NextCloser, proof.Wildcard)
	}
	if proof.ClosestEncloserRecord != ceRecord || proof.NextCloserRecord != nextRecord || proof.WildcardRecord != wildcardRecord {
		t.Fatal("proof did not select expected NSEC3 records")
	}

	upperHash := qHash
	if bytes.Compare(wildcardHash, upperHash) > 0 {
		upperHash = wildcardHash
	}
	wrapAll := syntheticNSEC3Record(t, bytes.Repeat([]byte{0xff}, sha1.Size), incrementHash(upperHash, 1), iterations, salt, bitmap, zone)
	wrapRecords := []*NSEC3Record{ceRecord, wrapAll}
	wrapProof, err := VerifyNXDOMAINProof(qname, zone, wrapRecords, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatalf("ring wrap proof: %v", err)
	}
	if wrapProof.NextCloserRecord != wrapAll || wrapProof.WildcardRecord != wrapAll {
		t.Fatalf("ring wrapping record should cover both proof targets: next=%p wildcard=%p wrap=%p",
			wrapProof.NextCloserRecord, wrapProof.WildcardRecord, wrapAll)
	}

	missingWildcard := []*NSEC3Record{ceRecord, nextRecord}
	if _, err := VerifyNXDOMAINProof(qname, zone, missingWildcard, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrWildcardNotCovered) {
		t.Fatalf("missing wildcard error = %v, want ErrWildcardNotCovered", err)
	}

	badWildcard := syntheticNSEC3Record(t, incrementHash(wildcardHash, 1), incrementHash(wildcardHash, 2), iterations, salt, bitmap, zone)
	badWildcardRecords := []*NSEC3Record{ceRecord, nextRecord, badWildcard}
	if _, err := VerifyNXDOMAINProof(qname, zone, badWildcardRecords, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrWildcardNotCovered) {
		t.Fatalf("uncovered wildcard error = %v, want ErrWildcardNotCovered", err)
	}

	missingNext := []*NSEC3Record{ceRecord, wildcardRecord}
	if _, err := VerifyNXDOMAINProof(qname, zone, missingNext, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrNextCloserNotCovered) {
		t.Fatalf("missing next closer error = %v, want ErrNextCloserNotCovered", err)
	}

	if _, err := VerifyNXDOMAINProof(qname, zone, []*NSEC3Record{nextRecord, wildcardRecord}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrNoClosestEncloser) {
		t.Fatalf("missing CE error = %v, want ErrNoClosestEncloser", err)
	}

	highIterationCE := syntheticNSEC3Record(t, ceHash, incrementHash(ceHash, 1), 1000, salt, bitmap, zone)
	if _, err := VerifyNXDOMAINProof(qname, zone, []*NSEC3Record{highIterationCE}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("high iterations error = %v, want ErrNSEC3Iterations", err)
	}
}

func TestVerifyNODATAProofForgeries(t *testing.T) {
	qname := mustEncodeTest(t, "nodata.example.")
	zone := mustEncodeTest(t, "example.")
	hashValue := mustNSEC3Hash(t, qname, 0, nil)
	cleanBitmap := encodeTypeBitmap(TypeNS, TypeSOA, TypeDNSKEY, TypeRRSIG)
	clean := syntheticNSEC3Record(t, hashValue, hashValue, 0, nil, cleanBitmap, zone)

	proof, err := VerifyNODATAProof(qname, TypeA, []*NSEC3Record{clean}, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatalf("clean NODATA proof: %v", err)
	}
	if proof.QType != TypeA || proof.Record != clean {
		t.Fatalf("unexpected NODATA proof: %+v", proof)
	}

	withA := syntheticNSEC3Record(t, hashValue, hashValue, 0, nil, encodeTypeBitmap(TypeA, TypeNS), zone)
	if _, err := VerifyNODATAProof(qname, TypeA, []*NSEC3Record{withA}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrTypeExists) {
		t.Fatalf("A bitmap forgery error = %v, want ErrTypeExists", err)
	}

	withCNAME := syntheticNSEC3Record(t, hashValue, hashValue, 0, nil, encodeTypeBitmap(TypeCNAME, TypeNS), zone)
	if _, err := VerifyNODATAProof(qname, TypeA, []*NSEC3Record{withCNAME}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrCNAMEExists) {
		t.Fatalf("CNAME bitmap forgery error = %v, want ErrCNAMEExists", err)
	}

	unrelated := syntheticNSEC3Record(t, bytes.Repeat([]byte{0x77}, sha1.Size), bytes.Repeat([]byte{0x78}, sha1.Size), 0, nil, cleanBitmap, zone)
	if _, err := VerifyNODATAProof(qname, TypeA, []*NSEC3Record{unrelated}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrNoMatchingNSEC3) {
		t.Fatalf("missing exact match error = %v, want ErrNoMatchingNSEC3", err)
	}

	highIterations := syntheticNSEC3Record(t, hashValue, hashValue, 1000, nil, cleanBitmap, zone)
	if _, err := VerifyNODATAProof(qname, TypeA, []*NSEC3Record{highIterations}, DefaultMaxNSEC3Iterations); !errors.Is(err, ErrNSEC3Iterations) {
		t.Fatalf("high iteration NODATA error = %v, want ErrNSEC3Iterations", err)
	}
}

func mustNSEC3Hash(t *testing.T, name []byte, iterations uint16, salt []byte) []byte {
	t.Helper()
	hashValue, err := NSEC3Hash(name, iterations, salt, DefaultMaxNSEC3Iterations)
	if err != nil {
		t.Fatalf("NSEC3Hash: %v", err)
	}
	return hashValue
}

func syntheticNSEC3Record(t *testing.T, owner, next []byte, iterations uint16, salt, bitmap []byte, zone []byte) *NSEC3Record {
	t.Helper()
	parsedBitmap, err := ParseTypeBitmap(bitmap)
	if err != nil {
		t.Fatalf("ParseTypeBitmap: %v", err)
	}
	return &NSEC3Record{
		HashAlgorithm: NSEC3HashSHA1,
		Iterations:    iterations,
		Salt:          append([]byte(nil), salt...),
		NextHash:      append([]byte(nil), next...),
		Bitmap:        append([]byte(nil), bitmap...),
		TypeBitmap:    parsedBitmap,
		OwnerHash:     append([]byte(nil), owner...),
		ZoneWire:      append([]byte(nil), zone...),
	}
}

type hashGap struct{ owner, next []byte }

func aroundHash(hashValue []byte) hashGap {
	value := new(big.Int).SetBytes(hashValue)
	owner := padHash20(new(big.Int).Sub(value, big.NewInt(1)))
	next := padHash20(new(big.Int).Add(value, big.NewInt(1)))
	return hashGap{owner: owner, next: next}
}

func incrementHash(hashValue []byte, delta int64) []byte {
	value := new(big.Int).SetBytes(hashValue)
	return padHash20(new(big.Int).Add(value, big.NewInt(delta)))
}

func padHash20(value *big.Int) []byte {
	raw := value.Bytes()
	if len(raw) > sha1.Size {
		panic("hash arithmetic overflowed SHA-1 length")
	}
	out := make([]byte, sha1.Size)
	copy(out[sha1.Size-len(raw):], raw)
	return out
}
