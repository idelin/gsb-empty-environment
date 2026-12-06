package hip

import (
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"encoding/binary"
	"fmt"
	"io"
)

// R1Counter is the RFC 7401 R1 generation counter value. Four reserved
// bytes precede the monotonically increasing 64-bit counter.
type R1Counter struct {
	Reserved uint32
	Counter  uint64
}

// Marshal encodes the R1_COUNTER parameter value.
func (c R1Counter) Marshal() []byte {
	out := make([]byte, 12)
	binary.BigEndian.PutUint32(out[0:4], c.Reserved)
	binary.BigEndian.PutUint64(out[4:12], c.Counter)
	return out
}

// ParseR1Counter parses an R1_COUNTER parameter value.
func ParseR1Counter(value []byte) (R1Counter, error) {
	if len(value) != 12 {
		return R1Counter{}, fmt.Errorf("%w: R1_COUNTER must be 12 bytes", ErrBadParameter)
	}
	return R1Counter{
		Reserved: binary.BigEndian.Uint32(value[0:4]),
		Counter:  binary.BigEndian.Uint64(value[4:12]),
	}, nil
}

// Puzzle is the PUZZLE parameter. RandomI is I from RFC 7401.
type Puzzle struct {
	Difficulty uint8
	Lifetime   uint8
	Opaque     uint16
	RandomI    [8]byte
}

// Marshal encodes the 12-byte PUZZLE parameter value.
func (p Puzzle) Marshal() []byte {
	out := make([]byte, 12)
	out[0] = p.Difficulty
	out[1] = p.Lifetime
	binary.BigEndian.PutUint16(out[2:4], p.Opaque)
	copy(out[4:12], p.RandomI[:])
	return out
}

// ParsePuzzle parses a PUZZLE parameter value.
func ParsePuzzle(value []byte) (Puzzle, error) {
	if len(value) != 12 {
		return Puzzle{}, fmt.Errorf("%w: PUZZLE must be 12 bytes", ErrBadParameter)
	}
	p := Puzzle{
		Difficulty: value[0],
		Lifetime:   value[1],
		Opaque:     binary.BigEndian.Uint16(value[2:4]),
	}
	copy(p.RandomI[:], value[4:12])
	return p, nil
}

// Parameter returns the PUZZLE TLV.
func (p Puzzle) Parameter() Parameter {
	return NewParameter(ParamPuzzle, p.Marshal())
}

// Solution is the SOLUTION parameter. RandomJ is J from RFC 7401.
type Solution struct {
	Difficulty uint8
	Reserved   uint8
	Opaque     uint16
	RandomI    [8]byte
	RandomJ    [8]byte
}

// Marshal encodes the 20-byte SOLUTION parameter value.
func (s Solution) Marshal() []byte {
	out := make([]byte, 20)
	out[0] = s.Difficulty
	out[1] = s.Reserved
	binary.BigEndian.PutUint16(out[2:4], s.Opaque)
	copy(out[4:12], s.RandomI[:])
	copy(out[12:20], s.RandomJ[:])
	return out
}

// ParseSolution parses a SOLUTION parameter value.
func ParseSolution(value []byte) (Solution, error) {
	if len(value) != 20 {
		return Solution{}, fmt.Errorf("%w: SOLUTION must be 20 bytes", ErrBadParameter)
	}
	s := Solution{
		Difficulty: value[0],
		Reserved:   value[1],
		Opaque:     binary.BigEndian.Uint16(value[2:4]),
	}
	copy(s.RandomI[:], value[4:12])
	copy(s.RandomJ[:], value[12:20])
	return s, nil
}

// Parameter returns the SOLUTION TLV.
func (s Solution) Parameter() Parameter {
	return NewParameter(ParamSolution, s.Marshal())
}

// PuzzleDigest computes SHA-256(I | initiator HIT | responder HIT | J).
func PuzzleDigest(i [8]byte, initiatorHIT, responderHIT HIT, j [8]byte) [32]byte {
	var buf [8 + 16 + 16 + 8]byte
	copy(buf[0:8], i[:])
	copy(buf[8:24], initiatorHIT[:])
	copy(buf[24:40], responderHIT[:])
	copy(buf[40:48], j[:])
	return sha256.Sum256(buf[:])
}

// RHASH is the RFC 7401 puzzle hash function.
func RHASH(i [8]byte, initiatorHIT, responderHIT HIT, j [8]byte) [32]byte {
	return PuzzleDigest(i, initiatorHIT, responderHIT, j)
}

// HasPuzzleDifficulty reports whether the K lowest-order bits of digest
// are all zero. Bit numbering follows the RFC: the least significant bit
// of the final digest octet is bit zero.
func HasPuzzleDifficulty(digest []byte, k int) bool {
	if k < 0 || k > 8*len(digest) {
		return false
	}
	full := k / 8
	for i := 0; i < full; i++ {
		if digest[len(digest)-1-i] != 0 {
			return false
		}
	}
	if rem := k % 8; rem != 0 {
		mask := byte(1<<rem) - 1
		if digest[len(digest)-1-full]&mask != 0 {
			return false
		}
	}
	return true
}

// VerifyPuzzleSolution checks that the solution is a valid RHASH proof for
// the challenge and the two HITs. Difficulty, I, and opaque data must also
// match the challenge, so lowering K cannot bypass the work factor.
func VerifyPuzzleSolution(challenge Puzzle, solution Solution, initiatorHIT, responderHIT HIT) error {
	if challenge.Difficulty > 64 {
		return fmt.Errorf("%w: K=%d exceeds SHA-256", ErrPuzzleDifficulty, challenge.Difficulty)
	}
	if solution.Difficulty != challenge.Difficulty {
		return fmt.Errorf("%w: solution K=%d, challenge K=%d", ErrPuzzleDifficulty, solution.Difficulty, challenge.Difficulty)
	}
	if solution.Opaque != challenge.Opaque {
		return fmt.Errorf("%w: opaque data mismatch", ErrPuzzleSolution)
	}
	if subtle.ConstantTimeCompare(solution.RandomI[:], challenge.RandomI[:]) != 1 {
		return fmt.Errorf("%w: random I mismatch", ErrPuzzleSolution)
	}
	digest := PuzzleDigest(solution.RandomI, initiatorHIT, responderHIT, solution.RandomJ)
	if !HasPuzzleDifficulty(digest[:], int(challenge.Difficulty)) {
		return ErrPuzzleSolution
	}
	return nil
}

// VerifySolution is an alias for VerifyPuzzleSolution.
func VerifySolution(challenge Puzzle, solution Solution, initiatorHIT, responderHIT HIT) error {
	return VerifyPuzzleSolution(challenge, solution, initiatorHIT, responderHIT)
}

// VerifyPuzzleHash verifies only the RHASH difficulty for the supplied I/J
// and HITs. This is useful when the opaque challenge data is authenticated
// separately by a stateless MAC.
func VerifyPuzzleHash(i, j [8]byte, k uint8, initiatorHIT, responderHIT HIT) error {
	if k > 64 {
		return fmt.Errorf("%w: K=%d exceeds SHA-256", ErrPuzzleDifficulty, k)
	}
	digest := PuzzleDigest(i, initiatorHIT, responderHIT, j)
	if !HasPuzzleDifficulty(digest[:], int(k)) {
		return ErrPuzzleSolution
	}
	return nil
}

// SolvePuzzle searches for a 64-bit J satisfying the challenge. The search
// is capped so a maliciously large K cannot cause unbounded CPU use.
func SolvePuzzle(challenge Puzzle, initiatorHIT, responderHIT HIT, rng io.Reader, maxAttempts uint64) (Solution, error) {
	if challenge.Difficulty > 64 {
		return Solution{}, fmt.Errorf("%w: K=%d exceeds SHA-256", ErrPuzzleDifficulty, challenge.Difficulty)
	}
	if rng == nil {
		rng = rand.Reader
	}
	if maxAttempts == 0 {
		shift := int(challenge.Difficulty) + 8
		if shift > 28 {
			shift = 28
		}
		maxAttempts = uint64(1) << shift
	}
	solution := Solution{
		Difficulty: challenge.Difficulty,
		Opaque:     challenge.Opaque,
		RandomI:    challenge.RandomI,
	}
	var seed [8]byte
	if _, err := io.ReadFull(rng, seed[:]); err != nil {
		return Solution{}, err
	}
	solution.RandomJ = seed
	for attempt := uint64(0); attempt < maxAttempts; attempt++ {
		digest := PuzzleDigest(solution.RandomI, initiatorHIT, responderHIT, solution.RandomJ)
		if HasPuzzleDifficulty(digest[:], int(challenge.Difficulty)) {
			return solution, nil
		}
		incrementJ(&solution.RandomJ)
	}
	return Solution{}, fmt.Errorf("%w: no J found after %d attempts", ErrPuzzleSolution, maxAttempts)
}

func incrementJ(j *[8]byte) {
	for i := len(j) - 1; i >= 0; i-- {
		j[i]++
		if j[i] != 0 {
			return
		}
	}
}
