package ikechild_test

import (
	"math/rand"
	"testing"

	"prescreen.local/ps-ffecf0f8fb/ikechild"
)

func TestInferESNWrapRules(t *testing.T) {
	const L = uint64(1 << 32)
	cases := []struct {
		name       string
		low        uint32
		anchor     uint64
		windowSize uint64
		want       uint64
	}{
		{"wrap forward after 0xffffffff", 0x00000003, 0xfffffffb, 64, L + 3},
		{"wrap exact boundary", 0x00000000, 0xffffffff, 64, L},
		{"late old-epoch packet after wrap", 0xffffffef, L + 0x10, 64, 0xffffffef},
		{"late previous epoch near boundary", 0xfffffffe, L + 0x10, 64, 0xfffffffe},
		{"same epoch new packet", 105, 100, 64, 105},
		{"same epoch reorder", 97, 100, 64, 97},
		{"ordinary in-window low", 42, 100, 128, 42},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got := ikechild.InferESN(tc.low, tc.anchor, tc.windowSize)
			if got != tc.want {
				t.Fatalf("InferESN(%#x, %#x, %d) = %#x, want %#x", tc.low, tc.anchor, tc.windowSize, got, tc.want)
			}
		})
	}
}

// TestESNOrderedCrossing2To32 drives a faithful monotonic counter from just
// below 2^32 through the wrap and verifies high-bit inference, acceptance
// of every distinct sequence and rejection of replays.
func TestESNOrderedCrossing2To32(t *testing.T) {
	w := ikechild.NewESNWindow(64)
	src := ikechild.NewSeqCounter(1<<32 - 8)

	var lastFull uint64
	var lastLow uint32
	for i := 0; i < 48; i++ {
		full, low := src.Next()
		lastFull, lastLow = full, low
		got, verdict := w.Check(low)
		if verdict != ikechild.VerdictAccept {
			t.Fatalf("packet %d full=%#x low=%#x verdict=%s", i, full, low, verdict)
		}
		if got != full {
			t.Fatalf("inferred full=%#x want %#x (wire low=%#x)", got, full, low)
		}
	}
	if anchor := w.Anchor(); anchor != lastFull {
		t.Fatalf("anchor=%#x want last full %#x", anchor, lastFull)
	}

	// The final wire value is an exact replay.
	if _, v := w.Check(lastLow); v != ikechild.VerdictReplay {
		t.Fatalf("last packet replay verdict=%s want replay", v)
	}
	// A pre-wrap value that was already seen (0xffffffff is the 9th packet).
	if _, v := w.Check(0xffffffff); v != ikechild.VerdictReplay {
		t.Fatalf("pre-wrap 0xffffffff verdict=%s want replay", v)
	}

	// A genuinely late packet from the old epoch (0xfffffff0 was never sent in
	// the ordered stream which started at 0xfffffff8) lies 55 behind the
	// anchor and must be inferred into the previous epoch and accepted.
	full, v := w.Check(0xfffffff0)
	if v != ikechild.VerdictAccept {
		t.Fatalf("late old-epoch packet verdict=%s", v)
	}
	if want := uint64(0xfffffff0); full != want {
		t.Fatalf("late inference full=%#x want %#x", full, want)
	}
	if _, v := w.Check(0xfffffff0); v != ikechild.VerdictReplay {
		t.Fatalf("late packet duplicate verdict=%s want replay", v)
	}

	st := w.Stats()
	if st.Accepted != 49 || st.Replayed != 3 {
		t.Fatalf("counters: accepted=%d replayed=%d (want 49/3)", st.Accepted, st.Replayed)
	}
}

// TestESNSmallWindowStale verifies eviction outside a narrow window after a
// 2^32 flip.
func TestESNSmallWindowStale(t *testing.T) {
	w := ikechild.NewESNWindow(8)
	src := ikechild.NewSeqCounter(0xfffffff0)
	var firstLow uint32
	for i := 0; i < 20; i++ {
		_, low := src.Next()
		if i == 0 {
			firstLow = low
		}
		if _, v := w.Check(low); v != ikechild.VerdictAccept {
			t.Fatalf("stream packet %d low=%#x verdict=%s", i, low, v)
		}
	}
	// The first sequence is now 19 positions behind the anchor; window width 8
	// rejects it as stale.
	if _, v := w.Check(firstLow); v != ikechild.VerdictStale {
		t.Fatalf("oldest seq verdict=%s want stale", v)
	}
	// The most recent sequence is a replay.
	lastLow := uint32(src.PeekNext() - 1)
	if _, v := w.Check(lastLow); v != ikechild.VerdictReplay {
		t.Fatalf("newest seq verdict=%s want replay", v)
	}
}

// TestESNShuffledWindow feeds one window-sized batch out of order and checks
// that every unique sequence is accepted exactly once and repeats rejected.
func TestESNShuffledWindow(t *testing.T) {
	const width = 32
	w := ikechild.NewESNWindow(width)
	seqs := make([]uint32, width)
	for i := range seqs {
		seqs[i] = uint32(1000 + i)
	}
	rng := rand.New(rand.NewSource(20261203))
	rng.Shuffle(len(seqs), func(i, j int) { seqs[i], seqs[j] = seqs[j], seqs[i] })

	for _, low := range seqs {
		if _, v := w.Check(low); v != ikechild.VerdictAccept {
			t.Fatalf("shuffled low=%d verdict=%s", low, v)
		}
	}
	for _, low := range seqs {
		if _, v := w.Check(low); v != ikechild.VerdictReplay {
			t.Fatalf("repeat low=%d verdict=%s want replay", low, v)
		}
	}
	st := w.Stats()
	if st.Accepted != width || st.Replayed != width {
		t.Fatalf("counters accepted=%d replayed=%d want %d/%d", st.Accepted, st.Replayed, width, width)
	}
}

// TestESNUnknownStateWindow checks the default window size constructor.
func TestESNDefaultWindow(t *testing.T) {
	w := ikechild.NewESNWindow(0)
	if st := w.Stats(); st.Size != ikechild.DefaultESNWindow {
		t.Fatalf("default size=%d want %d", st.Size, ikechild.DefaultESNWindow)
	}
}
