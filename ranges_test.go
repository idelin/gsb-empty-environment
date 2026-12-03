package homa

import "testing"

func TestSpanSetAddSubtractGaps(t *testing.T) {
	var s spanSet
	s.add(10, 20)
	s.add(0, 5)
	s.add(5, 10) // coalesces with both neighbours
	if got := s.size(); got != 20 {
		t.Fatalf("size = %d, want 20", got)
	}
	if len(s.spans) != 1 || s.spans[0] != (span{0, 20}) {
		t.Fatalf("spans = %v", s.spans)
	}

	s.subtract(3, 8)
	s.subtract(15, 18)
	want := []span{{0, 3}, {8, 15}, {18, 20}}
	if len(s.spans) != len(want) {
		t.Fatalf("spans = %v, want %v", s.spans, want)
	}
	for i := range want {
		if s.spans[i] != want[i] {
			t.Fatalf("spans = %v, want %v", s.spans, want)
		}
	}
	gaps := s.gaps(0, 20)
	wantGaps := []span{{3, 8}, {15, 18}}
	if len(gaps) != len(wantGaps) {
		t.Fatalf("gaps = %v, want %v", gaps, wantGaps)
	}
	for i := range wantGaps {
		if gaps[i] != wantGaps[i] {
			t.Fatalf("gaps = %v, want %v", gaps, wantGaps)
		}
	}
	if got := s.contiguousEnd(0, 20); got != 3 {
		t.Fatalf("contiguousEnd = %d, want 3", got)
	}
}
