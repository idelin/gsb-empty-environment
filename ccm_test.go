package edhoc

import (
	"bytes"
	"encoding/hex"
	"testing"
)

func TestAESCCMKnownAnswerRFC3610Vector1(t *testing.T) {
	key := mustHex(t, "c0c1c2c3c4c5c6c7c8c9cacbcccdcecf")
	nonce := mustHex(t, "00000003020100a0a1a2a3a4a5")
	aad := mustHex(t, "0001020304050607")
	plaintext := mustHex(t, "08090a0b0c0d0e0f101112131415161718191a1b1c1d1e")
	want := mustHex(t, "588c979a61c663d2f066d0c2c0f989806d5f6b61dac38417e8d12cfdf926e0")

	aead, err := newCCM(key, 13, 8)
	if err != nil {
		t.Fatal(err)
	}
	got := aead.Seal(nil, nonce, plaintext, aad)
	if !bytes.Equal(got, want) {
		t.Fatalf("CCM vector mismatch\n got %x\nwant %x", got, want)
	}
	decrypted, err := aead.Open(nil, nonce, got, aad)
	if err != nil {
		t.Fatal(err)
	}
	if !bytes.Equal(decrypted, plaintext) {
		t.Fatal("CCM round-trip mismatch")
	}
	got[len(got)-1] ^= 1
	if _, err := aead.Open(nil, nonce, got, aad); err == nil {
		t.Fatal("tampered CCM tag accepted")
	}
}

func TestAESCCMTag8AndTag16(t *testing.T) {
	key := mustHex(t, "000102030405060708090a0b0c0d0e0f")
	nonce := mustHex(t, "101112131415161718191a1b1c")
	aad := mustHex(t, "aabbcc")
	plaintext := mustHex(t, "48656c6c6f")
	for _, tc := range []struct {
		tag  int
		want string
	}{
		{tag: 8, want: "34841c2dd7ad3cbe5b6cefbdb0"},
		{tag: 16, want: "34841c2dd771faf083fad1e4d683b1a49f562ab1c1"},
	} {
		aead, err := newCCM(key, 13, tc.tag)
		if err != nil {
			t.Fatal(err)
		}
		if got := aead.Seal(nil, nonce, plaintext, aad); !bytes.Equal(got, mustHex(t, tc.want)) {
			t.Fatalf("tag %d mismatch: %x", tc.tag, got)
		}
	}
}

func mustHex(t *testing.T, s string) []byte {
	t.Helper()
	b, err := hex.DecodeString(s)
	if err != nil {
		t.Fatal(err)
	}
	return b
}
