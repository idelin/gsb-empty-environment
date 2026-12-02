package qstats

import (
	"hash/fnv"
	"math"
	"math/bits"
)

// HLL is a HyperLogLog cardinality sketch with no external dependencies.
// It estimates the number of distinct values (NDV) of a sample stream with
// the standard HyperLogLog bias correction and linear-counting fallback for
// small cardinalities.
type HLL struct {
	precision uint8
	m         uint32
	registers []uint8
}

// NewHLL creates an HLL sketch with the given precision p (4..18). The number
// of registers is 2^p; p=14 gives a standard error around 0.8%.
func NewHLL(precision uint8) (*HLL, error) {
	if precision < 4 || precision > 18 {
		return nil, ErrInvalidPrecision
	}
	m := uint32(1) << precision
	return &HLL{
		precision: precision,
		m:         m,
		registers: make([]uint8, m),
	}, nil
}

// NewDefaultHLL returns an HLL with precision 14.
func NewDefaultHLL() *HLL {
	h, _ := NewHLL(14)
	return h
}

// Precision returns the configured precision.
func (h *HLL) Precision() uint8 { return h.precision }

// AddValue hashes a scalar sample value into the sketch. nil values are
// counted as the single NULL distinct value (callers usually feed non-null
// values because NULL ratio is tracked separately).
func (h *HLL) AddValue(v any) {
	h.AddKey(canonKey(v))
}

// AddKey hashes an already-canonical string key.
func (h *HLL) AddKey(key string) {
	h.AddBytes([]byte(key))
}

// AddBytes hashes raw bytes into the sketch using FNV-1a 64.
func (h *HLL) AddBytes(b []byte) {
	fn := fnv.New64a()
	_, _ = fn.Write(b)
	hash := mix64(fn.Sum64())

	// Standard HLL convention: the top p bits select the register and the
	// leading-zero run is measured on the remaining low bits.
	index := hash >> (64 - h.precision)
	shifted := hash << h.precision
	rho := uint8(bits.LeadingZeros64(shifted)) + 1
	if rho > 64 {
		rho = 64
	}
	if rho > h.registers[index] {
		h.registers[index] = rho
	}
}

// mix64 is the SplitMix64 finalizer. FNV-1a has weak high-bit avalanche on
// short keys that differ only in trailing bytes; mixing the digest makes the
// HLL register index and run lengths uniformly distributed.
func mix64(x uint64) uint64 {
	x += 0x9e3779b97f4a7c15
	x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9
	x = (x ^ (x >> 27)) * 0x94d049bb133111eb
	return x ^ (x >> 31)
}

// Count returns the estimated number of distinct keys observed.
func (h *HLL) Count() uint64 {
	m := float64(h.m)
	var sum float64
	zeroRegisters := 0
	for _, r := range h.registers {
		if r == 0 {
			zeroRegisters++
			sum += 1
		} else {
			sum += math.Pow(2, -float64(r))
		}
	}

	alpha := 0.7213 / (1 + 1.079/m)
	estimate := alpha * m * m / sum

	// Small-range correction: linear counting when the sketch is sparse.
	if estimate <= 2.5*m && zeroRegisters > 0 {
		return uint64(m * math.Log(m/float64(zeroRegisters)))
	}
	return uint64(estimate + 0.5)
}

// Merge combines another sketch with the same precision by taking the
// per-register maximum. It enables partitioned/stream-parallel construction.
func (h *HLL) Merge(other *HLL) error {
	if other == nil {
		return nil
	}
	if h.precision != other.precision {
		return ErrHLLPrecisionMismatch
	}
	for i := range h.registers {
		if other.registers[i] > h.registers[i] {
			h.registers[i] = other.registers[i]
		}
	}
	return nil
}
