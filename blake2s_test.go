package wgverify_test

import (
	"encoding/hex"
	"hash"
	"strings"
	"testing"

	"formal.local/w02-a0d9cfa0d3"
)

// blake2sKAT vectors were produced with Node.js crypto.createHash("blake2s256")
// (OpenSSL BLAKE2s), covering empty, short, exact-block and multi-block inputs.
var blake2sKAT = []struct {
	name string
	in   []byte
	want string
}{
	{"empty", []byte{}, "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9"},
	{"abc", []byte("abc"), "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982"},
	{"fox", []byte("The quick brown fox jumps over the lazy dog"), "606beeec743ccbeff6cbcdf5d5302aa855c256c29b88c8ed331ea1a6bf3c8812"},
	{"pat1", patternBytes(1), "b480c25c1e06eea9e9c3e36754715cf0958e4d14b22a8c2a7bc34ebf75208602"},
	{"pat15", patternBytes(15), "b92e05ff1d6ce431c0fd0f2a9f4e8814857ed5f50ae7ecc4e20df975c6209d7c"},
	{"pat16", patternBytes(16), "4d26a7906141e85581e27b45a1456d14619ead709cc9fc0f481f5a4798debd64"},
	{"pat31", patternBytes(31), "143fb5496438caed27ccd5426ac2ef4510e6f7bc1c6cde0691343e804f457c98"},
	{"pat32", patternBytes(32), "1b45a277de5e381a515f31670a13db8055c2ee8a9105eaa69b0bcd1ebe98fca0"},
	{"pat33", patternBytes(33), "f633dadf745e68a732141ca036421a3dd6edcca7418664a3ae25cf5db4803018"},
	{"pat63", patternBytes(63), "6200ac9e33d28b2d2ed08ec902fa53ac4da9a0b469607f6526df92696b29b4d4"},
	{"pat64", patternBytes(64), "ea02c165725b42ba04a1e9eb5a12ad5db75d52297b69d83b8ce11895d144a8f4"},
	{"pat65", patternBytes(65), "ce85d4e6a3820eaca8d06a596b9c8e2dc1564a1f9ff270df917e1c6aad64a019"},
	{"pat100", patternBytes(100), "412262db0d678e7945bf78ce813522962c759a076717db35fe7138ed847ff2e8"},
	{"pat127", patternBytes(127), "ad597347a2770752f8e1698926d0f1d70cdd55cf6d889175c8aff216c05c7e1e"},
	{"pat128", patternBytes(128), "26df1814f244df0be714f13c2249100ccfa495f3494ac8ddf9129160d95573d0"},
	{"pat129", patternBytes(129), "0016263755d41d676ed40f3ffcf3a2bed30b627dc6838d4fe8aaaa99b4c0cae4"},
	{"pat256", patternBytes(256), "cf4556685ec5044554d44f7476cdc38d424718245819c6fb7ba6659940716035"},
	{"pat1000", patternBytes(1000), "f024a734ae8e157742ef76f89d18cbfd6ae0149d1f1976b57a4bb14c962431a8"},
}

func patternBytes(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte((i*37 + 11) & 0xff)
	}
	return b
}

func TestBLAKE2s256KnownAnswerVectors(t *testing.T) {
	for _, tc := range blake2sKAT {
		t.Run(tc.name, func(t *testing.T) {
			got := wgverify.BLAKE2s256(tc.in)
			if hex.EncodeToString(got[:]) != tc.want {
				t.Fatalf("BLAKE2s-256(%d bytes) = %x, want %s", len(tc.in), got, tc.want)
			}
		})
	}
}

func TestBLAKE2sStreamingMatchesOneShot(t *testing.T) {
	inputs := [][]byte{
		nil,
		[]byte("a"),
		patternBytes(64),
		patternBytes(130),
		[]byte(strings.Repeat("wireguard-mac-", 32)),
	}
	for _, in := range inputs {
		want := wgverify.BLAKE2s256(in)
		h := wgverify.NewBLAKE2s256()
		for _, chunk := range splitChunks(in, 7) {
			if _, err := h.Write(chunk); err != nil {
				t.Fatalf("write: %v", err)
			}
		}
		got := h.Sum(nil)
		if hex.EncodeToString(got) != hex.EncodeToString(want[:]) {
			t.Fatalf("streaming mismatch for len=%d", len(in))
		}
		// Reset and reuse must produce the same digest.
		h.Reset()
		_, _ = h.Write(in)
		if got := h.Sum(nil); hex.EncodeToString(got) != hex.EncodeToString(want[:]) {
			t.Fatalf("reset reuse mismatch for len=%d", len(in))
		}
	}
}

func TestBLAKE2sOutputSizesAndKeying(t *testing.T) {
	// BLAKE2s-128 empty must be a stable 16-byte value and differ from the
	// truncated BLAKE2s-256 digest (the output length is a parameter).
	d128, err := wgverify.BLAKE2s128Keyed(nil, []byte{})
	if err != nil {
		t.Fatal(err)
	}
	if len(d128) != 16 {
		t.Fatalf("len = %d, want 16", len(d128))
	}
	full := wgverify.BLAKE2s256([]byte{})
	if d128 == [16]byte(full[:16]) {
		t.Fatal("BLAKE2s-128 must not equal truncation of BLAKE2s-256")
	}

	// Keyed digest must change with the key and be reproducible.
	key := make([]byte, 32)
	for i := range key {
		key[i] = byte(i)
	}
	k1, err := wgverify.BLAKE2s256Keyed(key, []byte("mac1----"))
	if err != nil {
		t.Fatal(err)
	}
	k2, err := wgverify.BLAKE2s256Keyed(append([]byte{}, key...), []byte("mac1----"))
	if err != nil {
		t.Fatal(err)
	}
	if k1 != k2 {
		t.Fatal("keyed digest not deterministic")
	}
	key[0] ^= 0xff
	k3, _ := wgverify.BLAKE2s256Keyed(key, []byte("mac1----"))
	if k1 == k3 {
		t.Fatal("key change did not affect digest")
	}

	if _, err := wgverify.NewBLAKE2s(0, nil); err == nil {
		t.Fatal("expected error for outLen=0")
	}
	if _, err := wgverify.NewBLAKE2s(33, nil); err == nil {
		t.Fatal("expected error for outLen=33")
	}
	bigKey := make([]byte, 33)
	if _, err := wgverify.NewBLAKE2s(32, bigKey); err == nil {
		t.Fatal("expected error for key longer than 32 bytes")
	}

	var _ hash.Hash = wgverify.NewBLAKE2s256()
}

func splitChunks(in []byte, size int) [][]byte {
	var out [][]byte
	for i := 0; i < len(in); i += size {
		end := i + size
		if end > len(in) {
			end = len(in)
		}
		out = append(out, in[i:end])
	}
	if len(out) == 0 {
		out = append(out, []byte{})
	}
	return out
}
