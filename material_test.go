package aceoscore

import (
	"bytes"
	"errors"
	"testing"
)

func TestParseMaterialCanonicalRFC9203Labels(t *testing.T) {
	mat, err := ParseInputMaterial(testMaterialCBOR(t))
	if err != nil {
		t.Fatalf("ParseInputMaterial: %v", err)
	}
	if string(mat.ID) != "material-client-0001" {
		t.Fatalf("id = %q", mat.ID)
	}
	if !mat.VersionPresent || mat.Version != 2 {
		t.Fatalf("version = %d present=%v", mat.Version, mat.VersionPresent)
	}
	if len(mat.MasterSecret) != 32 || mat.MasterSecret[0] != 0x4d {
		t.Fatal("ms not parsed")
	}
	if mat.HKDFAlg != AlgHKDFSHA256 || mat.AEADAlg != AlgAESCCM1664128 {
		t.Fatalf("algs hkdf=%d alg=%d", mat.HKDFAlg, mat.AEADAlg)
	}
	if !bytes.Equal(mat.Salt, []byte{0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17}) {
		t.Fatalf("salt = %x", mat.Salt)
	}
	if !bytes.Equal(mat.ContextID, []byte{0x0a, 0x0b, 0x0c}) {
		t.Fatalf("contextId = %x", mat.ContextID)
	}
	if err := mat.Validate(DefaultMaterialPolicy()); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestParseMaterialTextKeys(t *testing.T) {
	m := map[any]any{
		"id":        []byte("text-id"),
		"version":   uint64(2),
		"ms":        bytes.Repeat([]byte{0x01}, 20),
		"hkdf":      "HKDF-HMAC-SHA-512",
		"alg":       "AES-CCM-16-128-128",
		"salt":      []byte{0x01, 0x02},
		"contextId": []byte{0x09},
	}
	mat, err := ParseInputMaterialMap(m)
	if err != nil {
		t.Fatal(err)
	}
	if mat.HKDFAlg != AlgHKDFSHA512 || mat.AEADAlg != AlgAESCCM16128128 {
		t.Fatalf("text alg resolution: hkdf=%d alg=%d", mat.HKDFAlg, mat.AEADAlg)
	}
	if err := mat.Validate(DefaultMaterialPolicy()); err != nil {
		t.Fatalf("Validate: %v", err)
	}
}

func TestParseMaterialLegacyOneBasedLabels(t *testing.T) {
	// Early draft numbering / prose ordering: 1=id, 2=ms, 3=version,
	// 4=hkdf, 5=alg, 6=salt, 7=contextId. Type+registry-aware resolution
	// must still recover the fields correctly.
	m := map[any]any{
		uint64(1): []byte{0x11},
		uint64(2): bytes.Repeat([]byte{0x5a}, 16),
		uint64(3): uint64(2),
		uint64(4): int64(AlgHKDFSHA256),
		uint64(5): int64(AlgAESCCM1664128),
		uint64(6): []byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08},
		uint64(7): []byte{0x77},
	}
	mat, err := ParseInputMaterialMap(m)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(mat.ID, []byte{0x11}) {
		t.Fatalf("legacy id = %x", mat.ID)
	}
	if len(mat.MasterSecret) != 16 {
		t.Fatalf("legacy ms len = %d", len(mat.MasterSecret))
	}
	if mat.Version != 2 {
		t.Fatalf("legacy version = %d", mat.Version)
	}
	if mat.HKDFAlg != -10 {
		t.Fatalf("legacy hkdf = %d", mat.HKDFAlg)
	}
	if mat.AEADAlg != 10 {
		t.Fatalf("legacy alg = %d", mat.AEADAlg)
	}
	if len(mat.Salt) != 8 || len(mat.ContextID) != 1 || mat.ContextID[0] != 0x77 {
		t.Fatalf("legacy salt/ctx wrong: salt=%x ctx=%x", mat.Salt, mat.ContextID)
	}
	if err := mat.Validate(DefaultMaterialPolicy()); err != nil {
		t.Fatalf("Validate legacy: %v", err)
	}
}

func TestMaterialRejectsMissingIDAndMS(t *testing.T) {
	cases := []struct {
		name string
		m    map[any]any
		want error
	}{
		{
			name: "missing id",
			m: map[any]any{
				uint64(2): bytes.Repeat([]byte{1}, 16),
				uint64(3): int64(-10), uint64(4): int64(10),
			},
			want: ErrMalformedMaterial,
		},
		{
			name: "empty id",
			m: map[any]any{
				uint64(0): []byte{},
				uint64(2): bytes.Repeat([]byte{1}, 16),
				uint64(3): int64(-10), uint64(4): int64(10),
			},
			want: ErrMalformedMaterial,
		},
		{
			name: "missing ms",
			m: map[any]any{
				uint64(0): []byte{1},
				uint64(3): int64(-10), uint64(4): int64(10),
			},
			want: ErrMalformedMaterial,
		},
		{
			name: "short ms",
			m: map[any]any{
				uint64(0): []byte{1},
				uint64(2): []byte("too-short"),
				uint64(3): int64(-10), uint64(4): int64(10),
			},
			want: ErrMalformedMaterial,
		},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			mat, err := ParseInputMaterialMap(tc.m)
			if err != nil {
				t.Fatalf("parse: %v", err)
			}
			err = mat.Validate(DefaultMaterialPolicy())
			if !errors.Is(err, tc.want) {
				t.Fatalf("Validate error = %v, want %v", err, tc.want)
			}
		})
	}
}

func TestMaterialNoSilentWeakAlgorithmFallback(t *testing.T) {
	// Missing algorithm fields must be rejected, never defaulted to a weak
	// suite by the RS validator.
	missingAlgs := map[any]any{
		uint64(0): []byte{1},
		uint64(2): bytes.Repeat([]byte{1}, 16),
	}
	mat, err := ParseInputMaterialMap(missingAlgs)
	if err != nil {
		t.Fatal(err)
	}
	if mat.HKDFAlg != 0 || mat.AEADAlg != 0 {
		t.Fatalf("expected zero unresolved algs, got hkdf=%d alg=%d", mat.HKDFAlg, mat.AEADAlg)
	}
	if err := mat.Validate(DefaultMaterialPolicy()); !errors.Is(err, ErrUnsupportedAlgorithm) {
		t.Fatalf("expected ErrUnsupportedAlgorithm, got %v", err)
	}

	// Unknown / bogus algorithm identifiers are rejected.
	bogus := map[any]any{
		uint64(0): []byte{1},
		uint64(2): bytes.Repeat([]byte{1}, 16),
		uint64(3): int64(-999),
		uint64(4): int64(9999),
	}
	mat2, _ := ParseInputMaterialMap(bogus)
	if err := mat2.Validate(DefaultMaterialPolicy()); !errors.Is(err, ErrUnsupportedAlgorithm) {
		t.Fatalf("bogus algs: expected ErrUnsupportedAlgorithm, got %v", err)
	}

	// An allow-list policy can additionally exclude the default suite.
	policy := DefaultMaterialPolicy()
	policy.AllowedAEAD = map[int64]bool{AlgA256GCM: true}
	mat3, _ := ParseInputMaterialMap(testMaterialMap())
	if err := mat3.Validate(policy); !errors.Is(err, ErrUnsupportedAlgorithm) {
		t.Fatalf("allow-list violation expected, got %v", err)
	}
}

func TestMaterialRejectsBadVersion(t *testing.T) {
	m := testMaterialMap()
	m[uint64(OSMatLabelVersion)] = uint64(1)
	mat, err := ParseInputMaterialMap(m)
	if err != nil {
		t.Fatal(err)
	}
	if err := mat.Validate(DefaultMaterialPolicy()); !errors.Is(err, ErrMalformedMaterial) {
		t.Fatalf("bad version: %v", err)
	}
}

func TestMaterialEncodeRoundTrip(t *testing.T) {
	mat, err := ParseInputMaterial(testMaterialCBOR(t))
	if err != nil {
		t.Fatal(err)
	}
	again, err := ParseInputMaterial(mat.Encode())
	if err != nil {
		t.Fatal(err)
	}
	if !mat.Equal(again) {
		t.Fatal("encode/parse round trip mismatch")
	}
}

func TestScopeTokenMatching(t *testing.T) {
	if !ContainsScope("temperature_h firmware_p", "temperature_h") {
		t.Fatal("expected scope match")
	}
	if ContainsScope("temperature_h", "firmware_p") {
		t.Fatal("unexpected scope match")
	}
	if ContainsScope("a b c", "b") != true {
		t.Fatal("middle token match failed")
	}
	// Exact token matching: prefixes must not grant.
	if ContainsScope("temperature", "temperature_h") {
		t.Fatal("prefix scope must not match")
	}
}
