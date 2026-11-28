package rack

import "testing"

func TestSequenceArithmeticWraparound(t *testing.T) {
	const nearMax = uint32(0xFFFFFFF0)

	if !SeqLess(nearMax, 0x10) {
		t.Fatalf("SeqLess(%#x, 0x10) = false, want true across 32-bit wrap", nearMax)
	}
	if SeqLess(0x10, nearMax) {
		t.Fatalf("SeqLess(0x10, %#x) = true, want false", nearMax)
	}
	if !SeqGreater(0x10, nearMax) {
		t.Fatalf("SeqGreater(0x10, %#x) = false, want true", nearMax)
	}
	if !SeqGreaterEq(0x10, 0x10) {
		t.Fatalf("SeqGreaterEq must treat equal sequence numbers as >=")
	}

	if got := SeqLen(nearMax, 0x10); got != 32 {
		t.Fatalf("SeqLen(%#x, 0x10) = %d, want 32", nearMax, got)
	}
	if !SeqInRange(0xFFFFFFF8, nearMax, 0x10) {
		t.Fatalf("wrapped range [%#x,0x10) must contain 0xFFFFFFF8", nearMax)
	}
	if SeqInRange(0x10, nearMax, 0x10) {
		t.Fatalf("half-open wrapped range must exclude its right edge")
	}
	if SeqInRange(0x20, nearMax, 0x10) {
		t.Fatalf("wrapped range [%#x,0x10) must not contain 0x20", nearMax)
	}

	if !rangesOverlap(nearMax, 0x10, 0xFFFFFFF8, 0x08) {
		t.Fatalf("ranges that both cross the wrap must overlap")
	}
	if !rangeContains(nearMax, 0x10, 0xFFFFFFF8, 0x08) {
		t.Fatalf("wrapped outer range must contain wrapped inner range")
	}
}

func TestSequenceBlockValidation(t *testing.T) {
	if (SACKBlock{Start: 10, End: 10}).Valid() {
		t.Fatalf("empty SACK block must be invalid")
	}
	if (SACKBlock{Start: 10, End: 9}).Valid() {
		t.Fatalf("SACK block claiming a length of 2^32-1 must be invalid")
	}
	if !(SACKBlock{Start: 0xFFFFFFF0, End: 0x10}).Valid() {
		t.Fatalf("wrapping SACK block must be valid")
	}
}
