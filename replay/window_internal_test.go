package replay

import "testing"

func bitSet(words []uint64, flat int) bool {
	return words[flat>>6]&(uint64(1)<<(uint(flat)&63)) != 0
}

// TestClearCyclicRangeWrap verifies the word-mask range clearer across the
// ring wrap boundary and at word edges.
func TestClearCyclicRangeWrap(t *testing.T) {
	w := New(Config{WidthBits: 2048})
	for i := range w.bitmap {
		w.bitmap[i] = ^uint64(0)
	}

	// Clear 16 bits starting at flat 2040: [2040..2047] and [0..7].
	w.clearCyclicRangeLocked(2040, 16)
	for f := 2040; f < 2048; f++ {
		if bitSet(w.bitmap, f) {
			t.Fatalf("bit %d should be cleared", f)
		}
	}
	for f := 0; f < 8; f++ {
		if bitSet(w.bitmap, f) {
			t.Fatalf("wrapped bit %d should be cleared", f)
		}
	}
	for f := 8; f < 2040; f++ {
		if !bitSet(w.bitmap, f) {
			t.Fatalf("bit %d should remain set", f)
		}
	}

	// Single-word range inside one word.
	for i := range w.bitmap {
		w.bitmap[i] = ^uint64(0)
	}
	w.clearCyclicRangeLocked(100, 3) // bits 100,101,102 in word 1
	for _, f := range []int{100, 101, 102} {
		if bitSet(w.bitmap, f) {
			t.Fatalf("bit %d should be cleared", f)
		}
	}
	for _, f := range []int{99, 103, 64, 127, 128} {
		if !bitSet(w.bitmap, f) {
			t.Fatalf("bit %d should remain set", f)
		}
	}

	// Range ending exactly at a word boundary (last in-word bit 63).
	for i := range w.bitmap {
		w.bitmap[i] = ^uint64(0)
	}
	w.clearCyclicRangeLocked(60, 8) // [60..67]: word0 bits60-63 + word1 bits0-3
	for f := 60; f < 68; f++ {
		if bitSet(w.bitmap, f) {
			t.Fatalf("boundary bit %d should be cleared", f)
		}
	}
	if !bitSet(w.bitmap, 59) || !bitSet(w.bitmap, 68) {
		t.Fatal("neighbor bits must survive word-boundary clear")
	}
}
