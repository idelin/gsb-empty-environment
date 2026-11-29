package cluster

import (
	"math/rand"
	"testing"
)

// crc16Reference is an independent bitwise (non-table) implementation.
func crc16Reference(data []byte) uint16 {
	var crc uint16
	for _, b := range data {
		crc ^= uint16(b) << 8
		for i := 0; i < 8; i++ {
			if crc&0x8000 != 0 {
				crc = (crc << 1) ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func TestCRC16KnownVectors(t *testing.T) {
	// Standard CRC-16/XMODEM check value.
	if got := CRC16([]byte("123456789")); got != 0x31C3 {
		t.Fatalf("CRC16(123456789) = %#04x, want 0x31C3", got)
	}
	if got := CRC16(nil); got != 0 {
		t.Fatalf("CRC16(empty) = %#04x, want 0", got)
	}
}

func TestCRC16AgainstReference(t *testing.T) {
	rng := rand.New(rand.NewSource(42))
	for i := 0; i < 2000; i++ {
		buf := make([]byte, rng.Intn(64))
		rng.Read(buf)
		if got, want := CRC16(buf), crc16Reference(buf); got != want {
			t.Fatalf("CRC16(%x) = %#04x, reference %#04x", buf, got, want)
		}
	}
}

func TestKeySlotKnownVectors(t *testing.T) {
	// Values cross-checked with `CLUSTER KEYSLOT` on a real Redis server.
	cases := map[string]uint16{
		"foo":                  12182,
		"somekey":              11058,
		"{user1000}.following": 3443,
		"{user1000}.followers": 3443,
	}
	for key, want := range cases {
		if got := KeySlot(key); got != want {
			t.Errorf("KeySlot(%q) = %d, want %d", key, got, want)
		}
	}
}
