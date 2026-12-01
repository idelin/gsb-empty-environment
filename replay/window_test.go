package replay_test

import (
	"errors"
	"math/rand"
	"sync"
	"sync/atomic"
	"testing"

	"prescreen.local/ps-f8aabe44e1/replay"
)

func requireOutcome(t *testing.T, got replay.Outcome, want replay.Outcome, seq uint64) {
	t.Helper()
	if got != want {
		t.Fatalf("Commit(%d): outcome=%v want %v", seq, got, want)
	}
}

func TestRotationThresholdConstant(t *testing.T) {
	// 2^64 - 2^13 == 0xFFFFFFFFFFFFE000
	const want uint64 = 0xFFFFFFFFFFFFE000
	if replay.RotationThreshold != want {
		t.Fatalf("RotationThreshold = %#x, want %#x", replay.RotationThreshold, want)
	}
	if replay.RotationThreshold != ^uint64(0)-(1<<13-1) {
		t.Fatalf("RotationThreshold derivation mismatch")
	}
}

func TestConfigValidationAndDefaults(t *testing.T) {
	w := replay.NewDefault()
	if w.Width() != replay.DefaultWidthBits || w.Width() != 2048 {
		t.Fatalf("default width = %d", w.Width())
	}
	// The zero Config value selects the secure defaults.
	if w0 := replay.New(replay.Config{}); w0.Width() != 2048 {
		t.Fatalf("zero Config width=%d want 2048", w0.Width())
	}
	for _, bad := range []int{64, 1024, 2047, 2049, 3000, 4096 + 1} {
		func() {
			defer func() {
				if recover() == nil {
					t.Fatalf("New(Config{WidthBits:%d}) expected panic", bad)
				}
			}()
			_ = replay.New(replay.Config{WidthBits: bad})
		}()
	}
	if got := replay.New(replay.Config{WidthBits: 4096}).Width(); got != 4096 {
		t.Fatalf("4096 width got %d", got)
	}
}

func TestFirstPacketDuplicateAndInvalid(t *testing.T) {
	w := replay.NewDefault()
	requireOutcome(t, w.Commit(0), replay.OutcomeInvalid, 0)
	if v := w.Check(0); v != replay.VerdictReplay {
		t.Fatalf("Check(0)=%v want Replay", v)
	}
	requireOutcome(t, w.Commit(1), replay.OutcomeCommitted, 1)
	requireOutcome(t, w.Commit(1), replay.OutcomeDuplicate, 1)
	requireOutcome(t, w.Commit(2), replay.OutcomeCommitted, 2)
	requireOutcome(t, w.Commit(2), replay.OutcomeDuplicate, 2)
	if v := w.Check(3); v != replay.VerdictAccept {
		t.Fatalf("Check(3)=%v want Accept", v)
	}
	if v := w.Check(1); v != replay.VerdictReplay {
		t.Fatalf("Check(1) after commit = %v want Replay", v)
	}
	if !w.Contains(1) || !w.Contains(2) || w.Contains(3) {
		t.Fatalf("Contains invariants wrong")
	}
	if w.Last() != 2 || w.CommitCount() != 2 {
		t.Fatalf("last=%d commits=%d", w.Last(), w.CommitCount())
	}
}

func TestFullWindowSlideAndBoundaries(t *testing.T) {
	w := replay.NewDefault()
	for seq := uint64(1); seq <= 2048; seq++ {
		requireOutcome(t, w.Commit(seq), replay.OutcomeCommitted, seq)
	}
	// The window exactly covers [1,2048]; both edges are duplicates.
	requireOutcome(t, w.Commit(1), replay.OutcomeDuplicate, 1)
	requireOutcome(t, w.Commit(2048), replay.OutcomeDuplicate, 2048)

	// Advance by one: the head slot alias of seq 1 is cleared. New window
	// is [2,2049].
	requireOutcome(t, w.Commit(2049), replay.OutcomeCommitted, 2049)
	requireOutcome(t, w.Commit(1), replay.OutcomeStale, 1)
	requireOutcome(t, w.Commit(2), replay.OutcomeDuplicate, 2)
	requireOutcome(t, w.Commit(2048), replay.OutcomeDuplicate, 2048)
	requireOutcome(t, w.Commit(2049), replay.OutcomeDuplicate, 2049)

	requireOutcome(t, w.Commit(2050), replay.OutcomeCommitted, 2050)
	requireOutcome(t, w.Commit(2049), replay.OutcomeDuplicate, 2049)

	// A jump of exactly one window width clears the whole ring.
	jump := w.Last() + 2048 // 4098
	requireOutcome(t, w.Commit(jump), replay.OutcomeCommitted, jump)
	requireOutcome(t, w.Commit(2050), replay.OutcomeStale, 2050)
	requireOutcome(t, w.Commit(2049), replay.OutcomeStale, 2049)
	// Gaps inside the new window are fresh and recorded.
	requireOutcome(t, w.Commit(jump-1), replay.OutcomeCommitted, jump-1)
	requireOutcome(t, w.Commit(jump-1), replay.OutcomeDuplicate, jump-1)
	requireOutcome(t, w.Commit(jump), replay.OutcomeDuplicate, jump)
}

func TestAdvanceClearsAliasedStaleBits(t *testing.T) {
	// Regression for the ring alias hazard: after filling the whole 2048-bit
	// ring, a small advance must clear the cyclic interval of advanced slots,
	// otherwise a never-received in-window sequence aliasing a one-window-old
	// bit would be falsely rejected as a replay.
	w := replay.NewDefault()
	for seq := uint64(1); seq <= 2048; seq++ {
		requireOutcome(t, w.Commit(seq), replay.OutcomeCommitted, seq)
	}
	// Advance 4 positions (2049..2052); slots alias seq 1..4.
	requireOutcome(t, w.Commit(2052), replay.OutcomeCommitted, 2052)

	// 2051 is inside the new window [5,2052], never received, but its ring
	// bit was previously occupied by seq 3. It must be accepted now.
	requireOutcome(t, w.Commit(2051), replay.OutcomeCommitted, 2051)
	requireOutcome(t, w.Commit(2051), replay.OutcomeDuplicate, 2051)
	requireOutcome(t, w.Commit(2050), replay.OutcomeCommitted, 2050)
	requireOutcome(t, w.Commit(2049), replay.OutcomeCommitted, 2049)
	// Seq 4 has fallen below the new lower bound 5.
	requireOutcome(t, w.Commit(4), replay.OutcomeStale, 4)
}

func TestLargeJumpClearsEntireBitmap(t *testing.T) {
	w := replay.NewDefault()
	for seq := uint64(1); seq <= 100; seq++ {
		requireOutcome(t, w.Commit(seq), replay.OutcomeCommitted, seq)
	}
	const huge uint64 = 1_000_000
	requireOutcome(t, w.Commit(huge), replay.OutcomeCommitted, huge)
	snap := w.BitmapSnapshot()
	popcount := 0
	for _, word := range snap {
		popcount += popcount64(word)
	}
	if popcount != 1 {
		t.Fatalf("after full-window jump bitmap popcount=%d want 1", popcount)
	}
	if w.Last() != huge {
		t.Fatalf("Last=%d want %d", w.Last(), huge)
	}
	if v := w.Check(1); v != replay.VerdictReplay {
		t.Fatalf("old seq after huge jump Check=%v want Replay", v)
	}
}

func TestAuthFailureLeavesWindowUntouched(t *testing.T) {
	w := replay.NewDefault()
	requireOutcome(t, w.Commit(1), replay.OutcomeCommitted, 1)
	requireOutcome(t, w.Commit(2), replay.OutcomeCommitted, 2)
	before := w.BitmapSnapshot()

	calls := 0
	failAuth := func(seq uint64) error {
		calls++
		return errors.New("AEAD: authentication tag mismatch")
	}

	res := w.Verify(9_999_999, failAuth)
	if res.Outcome != replay.OutcomeAuthFailed || res.Err == nil {
		t.Fatalf("Verify huge forged seq: outcome=%v err=%v", res.Outcome, res.Err)
	}
	if calls != 1 {
		t.Fatalf("auth callback calls=%d want 1", calls)
	}
	if w.Last() != 2 || w.CommitCount() != 2 {
		t.Fatalf("state polluted: last=%d commits=%d", w.Last(), w.CommitCount())
	}
	if after := w.BitmapSnapshot(); !equalWords(before, after) {
		t.Fatalf("bitmap mutated by failed authentication")
	}

	// A forged ceiling-crossing packet that fails AEAD must not retire the
	// generation or advance the window.
	res = w.Verify(replay.RotationThreshold, failAuth)
	if res.Outcome != replay.OutcomeAuthFailed {
		t.Fatalf("threshold forged packet outcome=%v want AuthFailed", res.Outcome)
	}
	if w.Retired() || w.Last() != 2 {
		t.Fatalf("failed threshold auth advanced/retired window: retired=%v last=%d", w.Retired(), w.Last())
	}

	// Early replay rejection must not invoke the authenticator at all.
	calls = 0
	res = w.Verify(1, failAuth)
	if res.Outcome != replay.OutcomeDuplicate || calls != 0 {
		t.Fatalf("replay Verify outcome=%v authCalls=%d", res.Outcome, calls)
	}

	// After a successful authentication the same huge jump commits.
	res = w.Verify(9_999_999, func(uint64) error { return nil })
	if !res.Committed() {
		t.Fatalf("authenticated huge jump outcome=%v err=%v", res.Outcome, res.Err)
	}
	if w.Last() != 9_999_999 {
		t.Fatalf("Last=%d", w.Last())
	}

	// Nil authenticator on a fresh sequence is a safe failure, not a
	// panic/commit.
	if r := w.Verify(w.Last()+1, nil); r.Outcome != replay.OutcomeAuthFailed {
		t.Fatalf("nil auth outcome=%v", r.Outcome)
	}
}

func TestRotationThresholdForcesRetirement(t *testing.T) {
	w := replay.NewDefault()
	requireOutcome(t, w.Commit(replay.RotationThreshold-1), replay.OutcomeCommitted, replay.RotationThreshold-1)
	if w.Retired() {
		t.Fatal("window retired before threshold")
	}
	requireOutcome(t, w.Commit(replay.RotationThreshold), replay.OutcomeRotation, replay.RotationThreshold)
	if !w.Retired() || w.Last() != replay.RotationThreshold {
		t.Fatalf("retired=%v last=%d", w.Retired(), w.Last())
	}
	if v := w.Check(replay.RotationThreshold + 1); v != replay.VerdictRotation {
		t.Fatalf("Check above threshold after retirement = %v want Rotation", v)
	}
	if v := w.Check(1); v != replay.VerdictRotation {
		t.Fatalf("Check(1) on retired window = %v want Rotation", v)
	}
	requireOutcome(t, w.Commit(1), replay.OutcomeRetired, 1)

	authCalls := 0
	res := w.Verify(replay.RotationThreshold+7, func(uint64) error { authCalls++; return nil })
	if res.Outcome != replay.OutcomeRetired || authCalls != 0 {
		t.Fatalf("Verify on retired window outcome=%v authCalls=%d", res.Outcome, authCalls)
	}

	// Installing a new generation resets the window.
	w.Reset()
	if w.Retired() || w.Last() != 0 || w.CommitCount() != 0 {
		t.Fatalf("Reset did not clear state: retired=%v last=%d commits=%d", w.Retired(), w.Last(), w.CommitCount())
	}
	requireOutcome(t, w.Commit(1), replay.OutcomeCommitted, 1)

	// Configurable low threshold exercises the same policy cheaply.
	w2 := replay.New(replay.Config{RotationThreshold: 100})
	requireOutcome(t, w2.Commit(99), replay.OutcomeCommitted, 99)
	requireOutcome(t, w2.Commit(100), replay.OutcomeRotation, 100)
	if !w2.Retired() {
		t.Fatal("low-threshold window not retired")
	}
}

func TestConcurrentSameSequenceSingleCommit(t *testing.T) {
	w := replay.NewDefault()
	var committed int64
	var wg sync.WaitGroup
	for g := 0; g < 32; g++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			res := w.Verify(42, func(uint64) error { return nil })
			if res.Committed() {
				atomic.AddInt64(&committed, 1)
			}
		}()
	}
	wg.Wait()
	if committed != 1 {
		t.Fatalf("exactly one concurrent commit expected, got %d", committed)
	}
	if res := w.Verify(42, func(uint64) error { return nil }); res.Committed() {
		t.Fatal("post-race replay must not commit")
	}
}

func TestConcurrentMixedWorkloadRace(t *testing.T) {
	w := replay.NewDefault()
	var wg sync.WaitGroup
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			base := uint64(g) * 1000
			for i := uint64(0); i < 100; i++ {
				seq := base + i
				switch g % 3 {
				case 0:
					_ = w.Commit(seq)
				case 1:
					_ = w.Check(seq)
				default:
					_ = w.Verify(seq, func(uint64) error {
						if i%7 == 0 {
							return errors.New("injected auth failure")
						}
						return nil
					})
				}
			}
		}(g)
	}
	wg.Wait()
	if want := uint64(15*1000 + 99); w.Last() != want {
		t.Fatalf("final Last=%d want max seq %d", w.Last(), want)
	}
}

// referenceWindow is a naive model of the committed-window policy used to
// cross-check the optimized bitmap under randomized operation streams.
type referenceWindow struct {
	last      uint64
	seen      map[uint64]bool
	retired   bool
	threshold uint64
}

func (r *referenceWindow) commit(seq uint64) replay.Outcome {
	if r.retired {
		return replay.OutcomeRetired
	}
	if seq == 0 {
		return replay.OutcomeInvalid
	}
	cross := seq >= r.threshold
	if r.last == 0 || seq > r.last {
		r.last = seq
		r.seen[seq] = true
		if cross {
			r.retired = true
			return replay.OutcomeRotation
		}
		return replay.OutcomeCommitted
	}
	if r.last-seq >= 2048 {
		return replay.OutcomeStale
	}
	if r.seen[seq] {
		return replay.OutcomeDuplicate
	}
	r.seen[seq] = true
	if cross {
		r.retired = true
		return replay.OutcomeRotation
	}
	return replay.OutcomeCommitted
}

func TestRandomizedModelEquivalence(t *testing.T) {
	const threshold = replay.RotationThreshold
	w := replay.New(replay.Config{RotationThreshold: threshold})
	ref := &referenceWindow{seen: make(map[uint64]bool), threshold: threshold}
	rng := rand.New(rand.NewSource(6479))

	head := uint64(0)
	for step := 0; step < 5000; step++ {
		var seq uint64
		switch rng.Intn(10) {
		case 0, 1, 2:
			// In-order-ish advance with small steps.
			head += uint64(rng.Intn(5)) + 1
			seq = head
		case 3, 4:
			// Out-of-order within the recent window.
			if head > 0 {
				seq = head - uint64(rng.Intn(2000))
			} else {
				seq = 1
			}
		case 5:
			// Replay a random previously seen-ish value.
			seq = uint64(rng.Intn(int(head) + 1))
		case 6, 7:
			// Large jump, sometimes crossing the whole window.
			head += uint64(rng.Intn(6000)) + 2048
			seq = head
		case 8:
			// Boundary probes around the window width.
			seq = head + uint64(rng.Intn(2050)) - 10
		default:
			seq = uint64(rng.Intn(100000))
		}
		if seq == 0 && rng.Intn(3) != 0 {
			seq = 1
		}
		got := w.Commit(seq)
		want := ref.commit(seq)
		if got != want {
			t.Fatalf("step %d seq=%d: window=%v model=%v (last window=%d model=%d)",
				step, seq, got, want, w.Last(), ref.last)
		}
	}
}

func popcount64(x uint64) int {
	n := 0
	for x != 0 {
		x &= x - 1
		n++
	}
	return n
}

func equalWords(a, b []uint64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
