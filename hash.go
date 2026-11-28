package nsec3

import (
	"crypto/sha1"
	"errors"
	"fmt"
)

// DefaultMaxIterations is the RFC 5155 validation limit that every validator
// is required to support. Higher iteration counts are rejected by default to
// avoid CPU amplification from untrusted NSEC3 records.
const DefaultMaxIterations uint16 = 150

// MaxIterations is kept as a short alias for DefaultMaxIterations.
const MaxIterations uint16 = DefaultMaxIterations

// MaxAllowedIterations is kept as an explicit alias for
// DefaultMaxIterations.
const MaxAllowedIterations uint16 = DefaultMaxIterations

// ErrIterationsTooHigh is returned when an NSEC3 iteration count exceeds the
// configured validation limit.
var ErrIterationsTooHigh = errors.New("nsec3: iteration count exceeds limit")

// IH implements the RFC 5155 iterated SHA-1 hash over an already-encoded
// wire-format owner name:
//
//	X = SHA1(x || salt)
//	repeat k times: X = SHA1(X || salt)
//
// The returned slice is a 20-byte SHA-1 digest. Callers handling untrusted
// iteration counts should use HashWireNameChecked or HashName, which enforce a
// limit.
func IH(salt, x []byte, k uint16) []byte {
	h := sha1.New()
	_, _ = h.Write(x)
	_, _ = h.Write(salt)
	sum := h.Sum(nil)
	for i := uint16(0); i < k; i++ {
		h.Reset()
		_, _ = h.Write(sum)
		_, _ = h.Write(salt)
		sum = h.Sum(sum[:0])
	}
	return append([]byte(nil), sum...)
}

// HashWireName hashes a canonical wire-format name with no iteration limit.
// It is intended for trusted inputs or for callers that have already applied
// their own policy.
func HashWireName(wire, salt []byte, iterations uint16) []byte {
	return IH(salt, wire, iterations)
}

// HashWireNameChecked is HashWireName with an iteration limit.
func HashWireNameChecked(wire, salt []byte, iterations, maxIterations uint16) ([]byte, error) {
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if iterations > maxIterations {
		return nil, fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, iterations, maxIterations)
	}
	return IH(salt, wire, iterations), nil
}

// IHChecked is IH with an iteration limit.
func IHChecked(salt, x []byte, iterations, maxIterations uint16) ([]byte, error) {
	return HashWireNameChecked(x, salt, iterations, maxIterations)
}

// HashName returns the 20-byte NSEC3 hash of a domain name. The name is
// canonicalized to lower-case wire format before hashing. Iterations above
// DefaultMaxIterations are rejected.
func HashName(name string, salt []byte, iterations uint16) ([]byte, error) {
	return HashNameWithLimit(name, salt, iterations, DefaultMaxIterations)
}

// HashNameWithLimit is HashName with a caller-selected iteration limit.
func HashNameWithLimit(name string, salt []byte, iterations, maxIterations uint16) ([]byte, error) {
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if iterations > maxIterations {
		return nil, fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, iterations, maxIterations)
	}
	wire, err := CanonicalWireName(name)
	if err != nil {
		return nil, err
	}
	return IH(salt, wire, iterations), nil
}

// HashNameBase32 returns the unpadded Base32Hex NSEC3 owner label for name.
func HashNameBase32(name string, salt []byte, iterations uint16) (string, error) {
	hash, err := HashName(name, salt, iterations)
	if err != nil {
		return "", err
	}
	return Base32HexEncode(hash), nil
}

// HashNameBase32WithLimit is HashNameBase32 with a custom iteration limit.
func HashNameBase32WithLimit(name string, salt []byte, iterations, maxIterations uint16) (string, error) {
	hash, err := HashNameWithLimit(name, salt, iterations, maxIterations)
	if err != nil {
		return "", err
	}
	return Base32HexEncode(hash), nil
}
