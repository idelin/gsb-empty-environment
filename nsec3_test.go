package dnssec

import (
	"bytes"
	"errors"
	"testing"
)

func TestNSEC3HashRFC5155Vectors(t *testing.T) {
	salt := []byte{0xaa, 0xbb, 0xcc, 0xdd}
	vectors := map[string]string{
		"example":     "0P9MHAVEQVM6T7VBL5LOP2U3T2RP3TOM",
		"a.example":   "35MTHGPGCU1QG68FAB165KLNSNK3DPVL",
		"ai.example":  "GJEQE526PLBF1G8MKLP59ENFD789NJGI",
		"ns1.example": "2T7B4G4VSA5SMI47K61MV5BV1A22BOJR",
	}
	for name, want := range vectors {
		got, err := NSEC3Hash(name, salt, 12)
		if err != nil {
			t.Fatalf("hash %s: %v", name, err)
		}
		if text := EncodeBase32Hex(got); text != want {
			t.Fatalf("H(%s) = %s, want %s", name, text, want)
		}
	}
	upper, err := NSEC3Hash("A.EXAMPLE", salt, 12)
	if err != nil {
		t.Fatal(err)
	}
	lower, err := NSEC3Hash("a.example", salt, 12)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(upper, lower) {
		t.Fatal("NSEC3 hash is not case-insensitive")
	}
	if _, err := NSEC3Hash("example", salt, DefaultMaxNSEC3Iterations+1); !errors.Is(err, ErrTooManyIterations) {
		t.Fatalf("high iteration error = %v, want ErrTooManyIterations", err)
	}
	if _, err := NSEC3HashWithAlgorithm("example", 2, 0, salt, 0); !errors.Is(err, ErrUnsupportedHashAlgorithm) {
		t.Fatalf("bad algorithm error = %v, want ErrUnsupportedHashAlgorithm", err)
	}
}

func TestNSEC3CircularCoverage(t *testing.T) {
	tests := []struct {
		name        string
		owner, next []byte
		target      []byte
		want        bool
	}{
		{"ordinary inside", []byte{0x10}, []byte{0x20}, []byte{0x18}, true},
		{"ordinary owner excluded", []byte{0x10}, []byte{0x20}, []byte{0x10}, false},
		{"ordinary next excluded", []byte{0x10}, []byte{0x20}, []byte{0x20}, false},
		{"wrap high", []byte{0x80}, []byte{0x20}, []byte{0x90}, true},
		{"wrap low", []byte{0x80}, []byte{0x20}, []byte{0x10}, true},
		{"wrap gap", []byte{0x80}, []byte{0x20}, []byte{0x40}, false},
		{"single ring high", []byte{0x50}, []byte{0x50}, []byte{0x51}, true},
		{"single ring low", []byte{0x50}, []byte{0x50}, []byte{0x4f}, true},
		{"single ring owner", []byte{0x50}, []byte{0x50}, []byte{0x50}, false},
	}
	for _, tc := range tests {
		if got := NSEC3Covers(tc.owner, tc.next, tc.target); got != tc.want {
			t.Errorf("%s: NSEC3Covers = %v, want %v", tc.name, got, tc.want)
		}
	}
}

func TestNSEC3SetRejectsMixedParameters(t *testing.T) {
	base := NSEC3Record{
		OwnerHash:     bytes.Repeat([]byte{0x01}, 20),
		HashAlgorithm: 1,
		NextHash:      bytes.Repeat([]byte{0x02}, 20),
		Salt:          []byte{1, 2, 3},
		Iterations:    5,
		Types:         []uint16{},
	}
	otherOwner := base
	otherOwner.OwnerHash = bytes.Repeat([]byte{0x03}, 20)

	cases := []struct {
		name string
		a, b NSEC3Record
		want error
	}{
		{"salt", base, func() NSEC3Record { r := otherOwner; r.Salt = []byte{1, 2, 4}; return r }(), ErrMixedNSEC3Parameters},
		{"iterations", base, func() NSEC3Record { r := otherOwner; r.Iterations = 6; return r }(), ErrMixedNSEC3Parameters},
		{"algorithm", base, func() NSEC3Record { r := otherOwner; r.HashAlgorithm = 2; return r }(), ErrMixedNSEC3Parameters},
		{"too many iterations", func() NSEC3Record { r := base; r.Iterations = DefaultMaxNSEC3Iterations + 1; return r }(), otherOwner, ErrTooManyIterations},
	}
	for _, tc := range cases {
		_, err := NewNSEC3Set([]NSEC3Record{tc.a, tc.b}, 0)
		if !errors.Is(err, tc.want) {
			t.Errorf("%s: error = %v, want %v", tc.name, err, tc.want)
		}
	}
}

func TestParseNSEC3RData(t *testing.T) {
	next := bytes.Repeat([]byte{0xab}, 20)
	bitmap, err := EncodeTypeBitMaps([]uint16{TypeA, TypeNS, TypeRRSIG})
	if err != nil {
		t.Fatal(err)
	}
	rdata := []byte{1, 1, 0, 3, 2, 0xde, 0xad, 20}
	rdata = append(rdata, next...)
	rdata = append(rdata, bitmap...)

	record, err := ParseNSEC3(rdata)
	if err != nil {
		t.Fatal(err)
	}
	if !record.OptOut || record.Iterations != 3 ||
		!bytes.Equal(record.Salt, []byte{0xde, 0xad}) ||
		!bytes.Equal(record.NextHash, next) ||
		!record.HasType(TypeA) || !record.HasType(TypeNS) || !record.HasType(TypeRRSIG) {
		t.Fatalf("record = %+v", record)
	}
	roundTrip, err := MarshalNSEC3RData(record)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(roundTrip, rdata) {
		t.Fatalf("round trip = %x, want %x", roundTrip, rdata)
	}

	bad := append([]byte(nil), rdata...)
	bad[4] = 40 // salt length exceeds available bytes
	if _, err := ParseNSEC3(bad); !errors.Is(err, ErrInvalidNSEC3) {
		t.Fatalf("bad NSEC3 error = %v", err)
	}
}
