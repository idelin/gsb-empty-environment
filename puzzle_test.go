package hip

import (
	"bytes"
	"crypto/rand"
	"errors"
	"testing"
)

func TestPuzzleSolveAndVerify(t *testing.T) {
	initiator := HIT{0x01}
	responder := HIT{0x02}
	puzzle := Puzzle{
		Difficulty: 6,
		Lifetime:   30,
		Opaque:     0x1234,
		RandomI:    [8]byte{0xde, 0xad, 0xbe, 0xef, 1, 2, 3, 4},
	}
	solution, err := SolvePuzzle(puzzle, initiator, responder, rand.Reader, 0)
	if err != nil {
		t.Fatal(err)
	}
	if err := VerifyPuzzleSolution(puzzle, solution, initiator, responder); err != nil {
		t.Fatalf("valid solution rejected: %v", err)
	}
	// The stateless representative found with a random seed may accidentally
	// satisfy the swapped-HIT hash too. Search for one where it does not, so
	// this test is deterministic rather than probabilistic.
	for {
		digestA := PuzzleDigest(solution.RandomI, initiator, responder, solution.RandomJ)
		digestB := PuzzleDigest(solution.RandomI, responder, initiator, solution.RandomJ)
		if HasPuzzleDifficulty(digestA[:], int(puzzle.Difficulty)) &&
			!HasPuzzleDifficulty(digestB[:], int(puzzle.Difficulty)) {
			break
		}
		incrementJ(&solution.RandomJ)
	}
	if err := VerifyPuzzleSolution(puzzle, solution, responder, initiator); !errors.Is(err, ErrPuzzleSolution) {
		t.Fatalf("swapped-HIT solution error = %v", err)
	}
}

func TestInsufficientPuzzleDifficultyRejected(t *testing.T) {
	initiator := HIT{0x01}
	responder := HIT{0x02}
	hard := Puzzle{Difficulty: 8, Opaque: 9, RandomI: [8]byte{1}}
	weak := Puzzle{Difficulty: 4, Opaque: 9, RandomI: hard.RandomI}
	solution, err := SolvePuzzle(weak, initiator, responder, rand.Reader, 0)
	if err != nil {
		t.Fatal(err)
	}
	if err := VerifyPuzzleSolution(hard, solution, initiator, responder); !errors.Is(err, ErrPuzzleDifficulty) {
		t.Fatalf("lower-K solution error = %v, want %v", err, ErrPuzzleDifficulty)
	}
	for {
		digest := PuzzleDigest(solution.RandomI, initiator, responder, solution.RandomJ)
		if HasPuzzleDifficulty(digest[:], int(weak.Difficulty)) &&
			!HasPuzzleDifficulty(digest[:], int(hard.Difficulty)) {
			break
		}
		incrementJ(&solution.RandomJ)
	}
	fake := solution
	fake.Difficulty = hard.Difficulty
	if err := VerifyPuzzleSolution(hard, fake, initiator, responder); !errors.Is(err, ErrPuzzleSolution) {
		t.Fatalf("fake-difficulty solution error = %v, want %v", err, ErrPuzzleSolution)
	}
}

func TestPuzzleLowBits(t *testing.T) {
	digest := make([]byte, 32)
	if !HasPuzzleDifficulty(digest, 32) {
		t.Fatalf("all-zero digest rejected")
	}
	digest[31] = 1
	if HasPuzzleDifficulty(digest, 1) {
		t.Fatalf("lowest bit set but K=1 accepted")
	}
	if !HasPuzzleDifficulty(digest, 0) {
		t.Fatalf("K=0 rejected")
	}
	digest[31] = 0x80
	if HasPuzzleDifficulty(digest, 8) {
		t.Fatalf("high bit of final byte incorrectly counted")
	}
	if !HasPuzzleDifficulty(digest, 7) {
		t.Fatalf("K=7 should ignore bit 7")
	}
}

func TestR1CounterEncoding(t *testing.T) {
	c := R1Counter{Reserved: 0, Counter: 0x0102030405060708}
	raw := c.Marshal()
	if len(raw) != 12 {
		t.Fatalf("R1_COUNTER length = %d", len(raw))
	}
	if !bytes.Equal(raw[:4], []byte{0, 0, 0, 0}) {
		t.Fatalf("reserved bytes are non-zero")
	}
	got, err := ParseR1Counter(raw)
	if err != nil || got.Counter != c.Counter {
		t.Fatalf("R1_COUNTER round trip = %+v, %v", got, err)
	}
}
