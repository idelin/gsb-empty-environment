package theta_test

import (
	"fmt"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

// BenchmarkUpdateString measures per-element ingestion cost for the default
// k = 4096 sketch at ten million unique keys (the target scale in the task).
func BenchmarkUpdateString(b *testing.B) {
	s := theta.New(theta.DefaultLGK)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		s.UpdateString(fmt.Sprintf("user-%d", i))
	}
	b.ReportMetric(float64(s.Count()), "retained")
}

// BenchmarkUpdateUint64 measures the raw-element path used by shard operators.
func BenchmarkUpdateUint64(b *testing.B) {
	s := theta.New(theta.DefaultLGK)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		s.UpdateUint64(uint64(i))
	}
}

// BenchmarkUnion merges two fully converged default-k sketches.
func BenchmarkUnion(b *testing.B) {
	a := theta.New(theta.DefaultLGK)
	c := theta.New(theta.DefaultLGK)
	for i := 0; i < 1_000_000; i++ {
		a.UpdateUint64(uint64(i))
		c.UpdateUint64(uint64(i + 500_000))
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_ = theta.Union(a, c)
	}
}

// BenchmarkMarshalBinary measures compact serialization of a full sketch.
func BenchmarkMarshalBinary(b *testing.B) {
	s := theta.New(theta.DefaultLGK)
	for i := 0; i < 1_000_000; i++ {
		s.UpdateUint64(uint64(i))
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_, _ = s.MarshalBinary()
	}
}
