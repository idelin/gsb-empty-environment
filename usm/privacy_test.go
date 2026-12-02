package usm

import (
	"bytes"
	"testing"
)

func TestAES128CFBPrivacyRoundTripAndIVBinding(t *testing.T) {
	key := bytes.Repeat([]byte{0x7a}, 32)
	salt := []byte{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08}
	privacy := &AES128Privacy{Salt: append([]byte(nil), salt...)}
	plaintext := []byte("SNMPv3 authPriv scoped PDU payload")
	timing := Timing{Boots: 3, Time: 1000}

	ciphertext, privacyParameters, err := privacy.Encrypt(key, plaintext, timing)
	if err != nil {
		t.Fatalf("AES encrypt: %v", err)
	}
	if !bytes.Equal(privacyParameters, salt) {
		t.Fatalf("privacy parameters = %x, want fixed salt %x", privacyParameters, salt)
	}
	if bytes.Equal(ciphertext, plaintext) {
		t.Fatal("ciphertext equals plaintext")
	}
	decrypted, err := privacy.Decrypt(key, ciphertext, privacyParameters, timing)
	if err != nil {
		t.Fatalf("AES decrypt: %v", err)
	}
	if !bytes.Equal(decrypted, plaintext) {
		t.Fatalf("round-trip plaintext mismatch: %x", decrypted)
	}

	wrongTiming := timing
	wrongTiming.Time++
	garbled, err := privacy.Decrypt(key, ciphertext, privacyParameters, wrongTiming)
	if err != nil {
		t.Fatalf("decrypt with wrong IV timing returned error: %v", err)
	}
	if bytes.Equal(garbled, plaintext) {
		t.Fatal("wrong EngineTime-derived IV produced valid plaintext")
	}
}

func TestDESCBCPrivacyRoundTripAndPadding(t *testing.T) {
	key := bytes.Repeat([]byte{0x42}, 32)
	salt := []byte{0x10, 0x20, 0x30, 0x40, 0x50, 0x60, 0x70, 0x80}
	privacy := &DESPrivacy{Salt: append([]byte(nil), salt...)}
	timing := Timing{Boots: 9, Time: 2000}

	for _, plaintext := range [][]byte{[]byte("aligned!"), []byte("nine-byte")} {
		ciphertext, privacyParameters, err := privacy.Encrypt(key, plaintext, timing)
		if err != nil {
			t.Fatalf("DES encrypt %q: %v", plaintext, err)
		}
		if len(ciphertext)%8 != 0 {
			t.Fatalf("ciphertext length %d is not DES block multiple", len(ciphertext))
		}
		decrypted, err := privacy.Decrypt(key, ciphertext, privacyParameters, timing)
		if err != nil {
			t.Fatalf("DES decrypt: %v", err)
		}
		if !bytes.HasPrefix(decrypted, plaintext) {
			t.Fatalf("DES round-trip prefix mismatch: got %x want prefix %x", decrypted, plaintext)
		}
	}

	if _, err := privacy.Decrypt(key, make([]byte, 7), salt, timing); err != ErrPrivacyParameter {
		t.Fatalf("short DES ciphertext error = %v, want ErrPrivacyParameter", err)
	}
}
