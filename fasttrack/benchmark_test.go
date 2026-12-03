package fasttrack

import "testing"

func BenchmarkFastTrackExclusiveLocation(b *testing.B) {
	detector := New(8)
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		detector.Write(0, i&1023)
		detector.Read(0, i&1023)
	}
}

func BenchmarkFastTrackSharedReadVector(b *testing.B) {
	detector := New(8)
	for thread := 0; thread < 8; thread++ {
		detector.Read(thread, 0)
	}
	b.ReportAllocs()
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		detector.Read(i&7, 0)
	}
}
