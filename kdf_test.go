package aceoscore

import (
	"bytes"
	"crypto/sha256"
	"encoding/hex"
	"testing"
)

// TestHKDFRFC5869Vector1 validates the internal HKDF implementation against
// RFC 5869 Test Case 1 (SHA-256).
func TestHKDFRFC5869Vector1(t *testing.T) {
	ikm := bytes.Repeat([]byte{0x0b}, 22)
	salt := []byte{
		0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07,
		0x08, 0x09, 0x0a, 0x0b, 0x0c,
	}
	info := []byte{
		0xf0, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7,
		0xf8, 0xf9,
	}
	// RFC 5869 Test Case 1 expected OKM (L=42, SHA-256).
	// Expected OKM from the RFC 5869 SHA-256 Test Case 1 vector (also
	// asserted by the Go standard library crypto/hkdf test table).
	want := "3cb25f25faacd57a90434f64d0362f2a" +
		"2d2d0a90cf1a5a4c5db02d56ecc4c5bf" +
		"34007208d5b887185865"
	got, err := HKDF(sha256.New, salt, ikm, info, 42)
	if err != nil {
		t.Fatal(err)
	}
	if hex.EncodeToString(got) != want {
		t.Fatalf("HKDF OKM mismatch\n got %s\nwant %s", hex.EncodeToString(got), want)
	}
	if len(got) != 42 {
		t.Fatalf("OKM length = %d", len(got))
	}
}

func TestBuildOSCOREInfoLayout(t *testing.T) {
	id := []byte{0x11}
	ctx := []byte{0x0a, 0x0b}
	info := BuildOSCOREInfo(id, ctx, AlgAESCCM1664128, KDFTypeKey, 16)
	v := mustDecode(t, info)
	arr, ok := v.([]any)
	if !ok || len(arr) != 5 {
		t.Fatalf("info must be 5-element array, got %#v", v)
	}
	if !bytes.Equal(arr[0].([]byte), id) {
		t.Fatalf("id element = %x", arr[0])
	}
	if !bytes.Equal(arr[1].([]byte), ctx) {
		t.Fatalf("id_context element = %x", arr[1])
	}
	if arr[2] != uint64(10) {
		t.Fatalf("alg_aead = %#v", arr[2])
	}
	if arr[3] != "Key" {
		t.Fatalf("type = %#v", arr[3])
	}
	if arr[4] != uint64(16) {
		t.Fatalf("L = %#v", arr[4])
	}

	// Absent ID Context encodes as CBOR null (0xf6), not an empty bstr.
	infoNoCtx := BuildOSCOREInfo(nil, nil, AlgAESCCM1664128, KDFTypeIV, 13)
	if infoNoCtx[len(infoNoCtx)-1] != 13 { // last element L=13 encoded as 0x0d
		t.Fatalf("unexpected tail: %x", infoNoCtx[len(infoNoCtx)-1])
	}
	decoded := mustDecode(t, infoNoCtx).([]any)
	if decoded[1] != nil {
		t.Fatalf("absent id_context must decode to nil, got %#v", decoded[1])
	}
	// The IV info uses empty id bstr (0x40) and type "IV".
	if decoded[3] != "IV" || !bytes.Equal(decoded[0].([]byte), []byte{}) {
		t.Fatalf("IV info id/type wrong: %#v", decoded)
	}
}

func TestCombineMasterSaltOrder(t *testing.T) {
	salt := []byte{0xaa}
	n1 := []byte{0x01, 0x02}
	n2 := []byte{0x03, 0x04}
	got := CombineMasterSalt(salt, n1, n2)
	want := []byte{0xaa, 0x01, 0x02, 0x03, 0x04}
	if !bytes.Equal(got, want) {
		t.Fatalf("Master Salt = %x want %x", got, want)
	}
}

func TestDeriveSecretsProperties(t *testing.T) {
	mat, err := ParseInputMaterial(testMaterialCBOR(t))
	if err != nil {
		t.Fatal(err)
	}
	salt := CombineMasterSalt(mat.Salt, rfcExampleN1, bytes.Repeat([]byte{0x77}, 8))
	id1 := []byte{0x11}
	id2 := []byte{0x22}

	s1, err := DeriveSecrets(mat, salt, id1, id2)
	if err != nil {
		t.Fatalf("DeriveSecrets: %v", err)
	}
	if len(s1.SenderKey) != 16 || len(s1.RecipientKey) != 16 {
		t.Fatalf("key lengths sender=%d recipient=%d", len(s1.SenderKey), len(s1.RecipientKey))
	}
	if len(s1.CommonIV) != 13 {
		t.Fatalf("Common IV length = %d (want 13 for AES-CCM-16-64-128)", len(s1.CommonIV))
	}
	if bytes.Equal(s1.SenderKey, s1.RecipientKey) {
		t.Fatal("Sender/Recipient keys must differ for distinct IDs")
	}
	if bytes.Equal(s1.SenderKey, s1.CommonIV) || bytes.Equal(s1.RecipientKey, s1.CommonIV) {
		t.Fatal("keys and IV must differ")
	}

	// Deterministic: same inputs -> same secrets.
	s2, err := DeriveSecrets(mat, salt, id1, id2)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(s1.SenderKey, s2.SenderKey) ||
		!bytes.Equal(s1.RecipientKey, s2.RecipientKey) ||
		!bytes.Equal(s1.CommonIV, s2.CommonIV) {
		t.Fatal("derivation not deterministic")
	}

	// Different N2 (different Master Salt) yields different keys.
	saltOther := CombineMasterSalt(mat.Salt, rfcExampleN1, bytes.Repeat([]byte{0x88}, 8))
	s3, err := DeriveSecrets(mat, saltOther, id1, id2)
	if err != nil {
		t.Fatal(err)
	}
	if bytes.Equal(s1.SenderKey, s3.SenderKey) || bytes.Equal(s1.CommonIV, s3.CommonIV) {
		t.Fatal("nonce reuse across exchanges must change derived secrets")
	}

	// Swapping ID roles must swap the derived keys (symmetric context pair).
	s4, err := DeriveSecrets(mat, salt, id2, id1)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(s1.SenderKey, s4.RecipientKey) || !bytes.Equal(s1.RecipientKey, s4.SenderKey) {
		t.Fatal("ID role mapping mismatch: RS sender key must equal peer recipient derivation")
	}
}

func TestDeriveSecretsRejectsConflictingIDs(t *testing.T) {
	mat, _ := ParseInputMaterial(testMaterialCBOR(t))
	salt := CombineMasterSalt(mat.Salt, rfcExampleN1, []byte{0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77, 0x77})
	_, err := DeriveSecrets(mat, salt, []byte{0x11}, []byte{0x11})
	requireErrorCode(t, err, ErrRecipientIDConflict)

	_, err = DeriveSecrets(mat, salt, nil, []byte{0x22})
	requireErrorCode(t, err, ErrRecipientIDConflict)
}

func TestDeriveSecretsSHA512AndGCMLengths(t *testing.T) {
	m := testMaterialMap()
	m[uint64(OSMatLabelHKDF)] = int64(AlgHKDFSHA512)
	m[uint64(OSMatLabelAlg)] = int64(AlgA256GCM)
	mat, err := ParseInputMaterialMap(m)
	if err != nil {
		t.Fatal(err)
	}
	salt := CombineMasterSalt(mat.Salt, rfcExampleN1, bytes.Repeat([]byte{0x77}, 8))
	s, err := DeriveSecrets(mat, salt, []byte{0x01}, []byte{0x02})
	if err != nil {
		t.Fatal(err)
	}
	if len(s.SenderKey) != 32 || len(s.RecipientKey) != 32 || len(s.CommonIV) != 12 {
		t.Fatalf("GCM/SHA512 lengths key=%d iv=%d", len(s.SenderKey), len(s.CommonIV))
	}
}

func TestOSCORENonceXORAlignment(t *testing.T) {
	iv := bytes.Repeat([]byte{0x00}, 13)
	iv[12] = 0x00
	piv := EncodePartialIV(1) // single byte 0x01, right-aligned
	nonce, err := OSCORENonce(iv, piv)
	if err != nil {
		t.Fatal(err)
	}
	if nonce[12] != 0x01 {
		t.Fatalf("PIV must XOR into the rightmost byte, got %x", nonce)
	}

	base := bytes.Repeat([]byte{0xab}, 13)
	nonce2, err := OSCORENonce(base, EncodePartialIV(0x0102))
	if err != nil {
		t.Fatal(err)
	}
	// PIV 0x0102 occupies the last two bytes.
	if nonce2[11] != base[11]^0x01 || nonce2[12] != base[12]^0x02 {
		t.Fatalf("multi-byte PIV alignment wrong: %x", nonce2)
	}

	if _, err := OSCORENonce([]byte{0x01}, []byte{0x01, 0x02}); err == nil {
		t.Fatal("PIV longer than IV must fail")
	}
}

func TestPartialIVEncodeDecodeBoundaries(t *testing.T) {
	cases := []uint64{0, 1, 255, 256, 65535, 65536, 1 << 32, 1 << 48, mathMaxUint64()}
	for _, seq := range cases {
		piv := EncodePartialIV(seq)
		got, err := DecodePartialIV(piv)
		if err != nil {
			t.Fatalf("decode %d: %v", seq, err)
		}
		if got != seq {
			t.Fatalf("seq %d round trip got %d (piv=%x)", seq, got, piv)
		}
	}
	if seq0 := EncodePartialIV(0); len(seq0) != 0 {
		t.Fatalf("seq 0 must encode as empty PIV, got %x", seq0)
	}
	if _, err := DecodePartialIV(make([]byte, 9)); err == nil {
		t.Fatal("9-byte PIV must be rejected")
	}
}

func mathMaxUint64() uint64 { return ^uint64(0) }
