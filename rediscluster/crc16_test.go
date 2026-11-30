package rediscluster

import "testing"

// referenceCRC16 is an independent bit-at-a-time XMODEM implementation used
// to validate the table-driven production code.
func referenceCRC16(data []byte) uint16 {
	var crc uint16
	for _, b := range data {
		crc ^= uint16(b) << 8
		for bit := 0; bit < 8; bit++ {
			if crc&0x8000 != 0 {
				crc = (crc << 1) ^ 0x1021
			} else {
				crc <<= 1
			}
		}
	}
	return crc
}

func TestCRC16KnownVector(t *testing.T) {
	// Canonical XMODEM check value for "123456789".
	if got := CRC16([]byte("123456789")); got != 0x31c3 {
		t.Fatalf("CRC16(\"123456789\") = %#04x, want 0x31c3", got)
	}
}

func TestCRC16EmptyAndReference(t *testing.T) {
	if got := CRC16(nil); got != 0 {
		t.Fatalf("CRC16(empty) = %#04x, want 0", got)
	}
	vectors := []string{
		"", "a", "hello world", "foo{bar}baz",
		string([]byte{0x00, 0xff, 0x10, 0x21, 0x7f, 0x80}),
		"the quick brown fox jumps over the lazy dog",
	}
	for _, v := range vectors {
		if got, want := CRC16([]byte(v)), referenceCRC16([]byte(v)); got != want {
			t.Fatalf("CRC16(%q) = %#04x, reference = %#04x", v, got, want)
		}
	}
}

func TestHashSlotRange(t *testing.T) {
	for i := 0; i < 10000; i++ {
		slot := HashSlot(keyForIteration(i))
		if slot < 0 || slot >= SlotCount {
			t.Fatalf("slot %d out of range for key %q", slot, keyForIteration(i))
		}
	}
}

func keyForIteration(i int) string {
	const digits = "0123456789abcdef"
	if i == 0 {
		return "k0"
	}
	out := "k"
	for i > 0 {
		out += string(digits[i%16])
		i /= 16
	}
	return out
}
