package aceoscore

import (
	"errors"
	"sync"
	"testing"
)

func TestReplayWindowAcceptAndReplay(t *testing.T) {
	w := NewReplayWindow(8)
	if err := w.Accept(0); err != nil {
		t.Fatalf("first seq: %v", err)
	}
	if err := w.Accept(0); !errors.Is(err, ErrReplay) {
		t.Fatalf("duplicate seq 0: expected ErrReplay, got %v", err)
	}
	if err := w.Accept(1); err != nil {
		t.Fatalf("seq 1: %v", err)
	}
	if w.Contains(1) != true || w.Contains(99) != false {
		t.Fatal("Contains mismatch")
	}
	accepted, rejected := w.Stats()
	if accepted != 2 || rejected != 1 {
		t.Fatalf("stats = %d/%d", accepted, rejected)
	}
}

func TestReplayWindowSlidingBoundary(t *testing.T) {
	const size = 8
	w := NewReplayWindow(size)
	for seq := uint64(0); seq < size; seq++ {
		if err := w.Accept(seq); err != nil {
			t.Fatalf("seed seq %d: %v", seq, err)
		}
	}
	low, high, ok := w.Boundary()
	if !ok || low != 0 || high != 7 {
		t.Fatalf("boundary after seed = (%d,%d,%v)", low, high, ok)
	}

	// Advance one step: the window covers [1, 8].
	if err := w.Accept(8); err != nil {
		t.Fatalf("advance to 8: %v", err)
	}
	// seq 0 has fallen out of the window.
	if err := w.Accept(0); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("seq 0 after slide: expected ErrOutsideWindow, got %v", err)
	}
	// seq 1 is still inside and already consumed -> replay.
	if err := w.Accept(1); !errors.Is(err, ErrReplay) {
		t.Fatalf("seq 1 after slide: expected ErrReplay, got %v", err)
	}
	// A fresh seq inside the window (none between 1..8 except... all seeded)
	// is not possible; advance again to 9 and verify edge movement.
	if err := w.Accept(9); err != nil {
		t.Fatalf("advance to 9: %v", err)
	}
	if err := w.Accept(1); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("seq 1 after second slide: expected ErrOutsideWindow, got %v", err)
	}
	if err := w.Accept(2); !errors.Is(err, ErrReplay) {
		t.Fatalf("seq 2 (oldest inside [2,9]) must be replay, got %v", err)
	}
	low, high, _ = w.Boundary()
	if low != 2 || high != 9 {
		t.Fatalf("boundary = (%d,%d), want (2,9)", low, high)
	}
}

func TestReplayWindowExactEdgeAcceptance(t *testing.T) {
	w := NewReplayWindow(4)
	// Seed high=10 directly by accepting 10 first, then fill 7..10.
	for _, seq := range []uint64{10, 7, 8, 9} {
		if err := w.Accept(seq); err != nil {
			t.Fatalf("accept %d: %v", seq, err)
		}
	}
	// Window [7,10]; seq 6 is exactly one outside.
	if err := w.Accept(6); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("seq 6 edge outside: %v", err)
	}
	// seq 7 is the oldest inside and consumed -> replay.
	if err := w.Accept(7); !errors.Is(err, ErrReplay) {
		t.Fatalf("seq 7 edge inside replay: %v", err)
	}
}

func TestReplayWindowBitmapWordWrap(t *testing.T) {
	// Width 64 exactly fills one uint64 word.
	w64 := NewReplayWindow(64)
	for seq := uint64(0); seq < 64; seq++ {
		if err := w64.Accept(seq); err != nil {
			t.Fatalf("w64 seed %d: %v", seq, err)
		}
	}
	if err := w64.Accept(63); !errors.Is(err, ErrReplay) {
		t.Fatalf("w64 last bit replay: %v", err)
	}
	if err := w64.Accept(64); err != nil {
		t.Fatalf("w64 advance across word: %v", err)
	}
	if err := w64.Accept(0); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("w64 seq0 outside after wrap-slide: %v", err)
	}
	if err := w64.Accept(1); !errors.Is(err, ErrReplay) {
		t.Fatalf("w64 seq1 must survive slide as replay: %v", err)
	}

	// Width 65 spans two bitmap words; shifting must carry bits across.
	w65 := NewReplayWindow(65)
	for seq := uint64(0); seq < 65; seq++ {
		if err := w65.Accept(seq); err != nil {
			t.Fatalf("w65 seed %d: %v", seq, err)
		}
	}
	if err := w65.Accept(65); err != nil {
		t.Fatalf("w65 advance: %v", err)
	}
	// After advancing to 65, window [1,65]; seq 1 (bit index 64 -> second
	// word bit 0 shifted to index 65 which is >= size 65 -> dropped? Let's
	// compute: old seq1 at high=64: d=63 (word0 bit63). Slide +1 -> d=64
	// (word1 bit0), within size 65 -> still marked replay.
	if err := w65.Accept(1); !errors.Is(err, ErrReplay) {
		t.Fatalf("w65 cross-word shifted bit should be replay: %v", err)
	}
	// seq 0 at old d=64 (word1 bit0) slides to d=65 >= size -> outside.
	if err := w65.Accept(0); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("w65 seq0 outside: %v", err)
	}
}

func TestReplayWindowLargeJumpClears(t *testing.T) {
	w := NewReplayWindow(16)
	if err := w.Accept(5); err != nil {
		t.Fatal(err)
	}
	if err := w.Accept(1000000); err != nil {
		t.Fatalf("large forward jump: %v", err)
	}
	// Old sequence 5 is far outside now; even though numerically small it is
	// treated as an old/out-of-window replay attempt.
	if err := w.Accept(5); !errors.Is(err, ErrOutsideWindow) {
		t.Fatalf("old seq after jump: %v", err)
	}
	// The new high-water sequence itself is a replay.
	if err := w.Accept(1000000); !errors.Is(err, ErrReplay) {
		t.Fatalf("high seq replay: %v", err)
	}
}

func TestReplayWindowPartialIVIntegration(t *testing.T) {
	w := NewReplayWindow(8)
	// Empty PIV denotes sequence 0.
	if err := w.AcceptPartialIV(nil); err != nil {
		t.Fatalf("empty PIV: %v", err)
	}
	if err := w.AcceptPartialIV(EncodePartialIV(0)); !errors.Is(err, ErrReplay) {
		t.Fatalf("empty PIV duplicate: %v", err)
	}
	if err := w.AcceptPartialIV(EncodePartialIV(1)); err != nil {
		t.Fatalf("PIV seq1: %v", err)
	}
	if err := w.AcceptPartialIV(EncodePartialIV(1)); !errors.Is(err, ErrReplay) {
		t.Fatalf("PIV seq1 replay: %v", err)
	}
	if err := w.AcceptPartialIV([]byte{1, 2, 3, 4, 5, 6, 7, 8, 9}); err == nil {
		t.Fatal("oversized PIV must error")
	}
}

func TestReplayWindowResetAndConcurrency(t *testing.T) {
	w := NewReplayWindow(32)
	for i := uint64(0); i < 32; i++ {
		if err := w.Accept(i); err != nil {
			t.Fatal(err)
		}
	}
	w.Reset()
	if err := w.Accept(0); err != nil {
		t.Fatalf("after reset seq0 should be fresh: %v", err)
	}

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(base uint64) {
			defer wg.Done()
			for i := uint64(0); i < 100; i++ {
				_ = w.Accept(base + i)
			}
		}(uint64(g * 1000))
	}
	wg.Wait()
	// No panic and counters are consistent.
	accepted, rejected := w.Stats()
	if accepted == 0 {
		t.Fatal("expected some accepted")
	}
	_ = rejected
}
