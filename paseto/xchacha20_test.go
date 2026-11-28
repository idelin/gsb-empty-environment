package paseto

import (
	"bytes"
	"encoding/hex"
	"testing"
)

// RFC 8439 Section 2.4.2 block-function known answer (counter = 1).
func TestChaCha20BlockRFC8439(t *testing.T) {
	key := mustKey32(t, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")
	nonce := mustNonce12(t, "000000090000004a00000000")
	block := chacha20Block(key, nonce, 1)
	want := "10f1e7e4d13b5915500fdd1fa32071c4c7d1f4c733c068030422aa9ac3d46c4ed2826446079faa0914c2d705d98b02a2b5129cd1de164eb9cbd083e8a2503c4e"
	if hex.EncodeToString(block[:]) != want {
		t.Fatalf("chacha20 block mismatch\ngot:  %s\nwant: %s", hex.EncodeToString(block[:]), want)
	}
}

// The IETF stream over 64 zero bytes starting at counter 1 is exactly the
// RFC 8439 block-function output, validating the counter/stream plumbing.
func TestChaCha20StreamMatchesBlock(t *testing.T) {
	key := mustKey32(t, "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f")
	nonce := mustNonce12(t, "000000090000004a00000000")
	block := chacha20Block(key, nonce, 1)
	dst := make([]byte, 64)
	chacha20XOR(dst, make([]byte, 64), key, nonce)
	if !bytes.Equal(dst, block[:]) {
		t.Fatal("64-byte keystream does not equal counter-1 block")
	}
}

// All-zero HChaCha20 is a stable, published known-answer check for the key
// extension used by XChaCha20.
func TestHChaCha20ZeroKAT(t *testing.T) {
	out := hChaCha20([32]byte{}, [16]byte{})
	want := "1140704c328d1d5d0e30086cdf209dbd6a43b8f41518a11cc387b669b2ee6586"
	if hex.EncodeToString(out[:]) != want {
		t.Fatalf("HChaCha20 zero KAT mismatch\ngot:  %s\nwant: %s", hex.EncodeToString(out[:]), want)
	}
}

// XChaCha20 must be self-inverse and preserve length across block boundaries.
func TestXChaCha20RoundTrip(t *testing.T) {
	key := mustKey32(t, "0102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f20")
	var nonce [24]byte
	for i := range nonce {
		nonce[i] = byte(i + 1)
	}
	for _, n := range []int{0, 1, 63, 64, 65, 255, 256, 1000} {
		pt := make([]byte, n)
		for i := range pt {
			pt[i] = byte(i * 3)
		}
		ct := make([]byte, n)
		if err := xChaCha20XOR(ct, pt, key, nonce); err != nil {
			t.Fatal(err)
		}
		if n > 0 && bytes.Equal(ct, pt) {
			t.Fatalf("n=%d ciphertext equals plaintext", n)
		}
		back := make([]byte, n)
		if err := xChaCha20XOR(back, ct, key, nonce); err != nil {
			t.Fatal(err)
		}
		if !bytes.Equal(back, pt) {
			t.Fatalf("n=%d XChaCha20 not self-inverse", n)
		}
	}
}

// Different nonces must produce independent keystreams.
func TestXChaCha20NonceSensitivity(t *testing.T) {
	key := [32]byte{9, 8, 7}
	n1 := [24]byte{}
	n2 := [24]byte{}
	n2[23] = 1
	pt := make([]byte, 128)
	for i := range pt {
		pt[i] = byte(i)
	}
	c1, c2 := make([]byte, 128), make([]byte, 128)
	_ = xChaCha20XOR(c1, pt, key, n1)
	_ = xChaCha20XOR(c2, pt, key, n2)
	if bytes.Equal(c1, c2) {
		t.Fatal("distinct nonces produced identical keystreams")
	}
}

func mustKey32(t *testing.T, h string) [32]byte {
	t.Helper()
	b, err := hex.DecodeString(h)
	if err != nil {
		t.Fatal(err)
	}
	var k [32]byte
	copy(k[:], b)
	return k
}

func mustNonce12(t *testing.T, h string) [12]byte {
	t.Helper()
	b, err := hex.DecodeString(h)
	if err != nil {
		t.Fatal(err)
	}
	var n [12]byte
	copy(n[:], b)
	return n
}
