package tailsampling

import (
	"hash/fnv"
)

// TraceHash returns the deterministic 64-bit hash of a TraceID: FNV-1a feeds a
// splitmix64-style avalanche finalizer. The finalizer is deliberate: raw
// FNV-1a has weak diffusion for structured/sequential TraceIDs (common with
// gateway-generated IDs and shared prefixes), which would skew ratio sampling.
// The same TraceID always maps to the same value across calls, goroutines and
// process restarts, so a trace is sampled consistently regardless of worker.
func TraceHash(traceID string) uint64 {
	h := fnv.New64a()
	_, _ = h.Write([]byte(traceID))
	return mix64(h.Sum64())
}

// mix64 is the splitmix64 finalizer: it spreads every input bit across the
// full 64-bit output so nearby inputs produce unrelated hashes.
func mix64(x uint64) uint64 {
	x ^= x >> 30
	x *= 0xbf58476d1ce4e5b9
	x ^= x >> 27
	x *= 0x94d049bb133111eb
	x ^= x >> 31
	return x
}

// HashRatioMatch reports whether traceID belongs to the deterministic sampling
// fraction ratio, where ratio is in [0,1]. ratio <= 0 matches nothing and
// ratio >= 1 matches every TraceID.
func HashRatioMatch(traceID string, ratio float64) bool {
	if ratio <= 0 {
		return false
	}
	if ratio >= 1 {
		return true
	}
	h := TraceHash(traceID)
	limitFloat := ratio * float64(1<<64)
	if limitFloat >= float64(1<<64) {
		return true
	}
	limit := uint64(limitFloat)
	return h < limit
}

// HashFraction maps a TraceID hash to the half-open interval [0,1).
func HashFraction(traceID string) float64 {
	return float64(TraceHash(traceID)) / float64(1<<64)
}
