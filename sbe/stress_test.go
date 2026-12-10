package sbe_test

import (
	"io"
	"os"
	"runtime"
	"syscall"
	"testing"
	"time"

	"formal.local/w10b3-2a083e87ec/sbe"
)

type cycleReader struct {
	data      []byte
	pos       int
	remaining int64
}

func (r *cycleReader) Read(p []byte) (int, error) {
	if r.remaining <= 0 {
		return 0, io.EOF
	}
	if r.pos >= len(r.data) {
		r.pos = 0
	}
	n := copy(p, r.data[r.pos:])
	if int64(n) > r.remaining {
		n = int(r.remaining)
	}
	r.pos += n
	r.remaining -= int64(n)
	if n == 0 {
		return 0, io.EOF
	}
	return n, nil
}

func TestStressOneGBResource(t *testing.T) {
	if os.Getenv("SBE_STRESS") == "" {
		t.Skip("set SBE_STRESS=1 to run the one-gigabyte resource stress test")
	}

	fixture := newFixture(t)
	const targetBytes int64 = 1 << 30
	cycles := targetBytes / int64(len(fixture.stream))
	totalBytes := cycles * int64(len(fixture.stream))
	reader := &cycleReader{data: fixture.stream, remaining: totalBytes}

	var before, after runtime.MemStats
	runtime.GC()
	runtime.ReadMemStats(&before)

	start := time.Now()
	err := sbe.Decode(reader, fixture.schema, nopHandler{}, sbe.WithPaths(false))
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("stress decode: %v", err)
	}

	runtime.GC()
	runtime.ReadMemStats(&after)
	mebibytes := float64(totalBytes) / (1 << 20)
	throughput := mebibytes / elapsed.Seconds()
	t.Logf("decoded %.2f MiB in %s: %.1f MiB/s (%.1f MB/s)",
		mebibytes, elapsed, throughput, float64(totalBytes)/elapsed.Seconds()/1e6)
	t.Logf("memory before: HeapAlloc=%d KiB HeapSys=%d KiB Sys=%d KiB",
		before.HeapAlloc/1024, before.HeapSys/1024, before.Sys/1024)
	t.Logf("memory after:  HeapAlloc=%d KiB HeapSys=%d KiB Sys=%d KiB NumGC=%d",
		after.HeapAlloc/1024, after.HeapSys/1024, after.Sys/1024, after.NumGC)
	var usage syscall.Rusage
	if err := syscall.Getrusage(syscall.RUSAGE_SELF, &usage); err == nil {
		t.Logf("rusage.MaxRSS raw=%d (Darwin reports bytes; Linux reports KiB)", usage.Maxrss)
	}

	if after.HeapAlloc > 64<<20 {
		t.Fatalf("live heap %.1f MiB exceeds 64 MiB", float64(after.HeapAlloc)/(1<<20))
	}
}
