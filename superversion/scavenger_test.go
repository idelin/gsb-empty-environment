package superversion

import (
	"os"
	"path/filepath"
	"testing"
	"time"
)

func TestScavengerChunkedRateLimit(t *testing.T) {
	dir := t.TempDir()
	const fileSize = 4096
	const chunk = 256
	// 1 KiB/s => 4096 bytes must take roughly 4 seconds of quota waits.
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 1024, ChunkSize: chunk})

	var jobs []ScavengeJob
	for i := 0; i < 2; i++ {
		num := uint64(i + 1)
		path := writeSST(t, dir, num, fileSize)
		jobs = append(jobs, ScavengeJob{Path: path, FileNumber: num, Size: fileSize})
	}

	start := time.Now()
	if err := sc.Enqueue(jobs); err != nil {
		t.Fatalf("enqueue: %v", err)
	}
	sc.WaitIdle()
	elapsed := time.Since(start)

	stats := sc.Stats()
	if stats.Completed != 2 || stats.Failed != 0 {
		t.Fatalf("stats: %+v", stats)
	}
	if stats.BytesReclaimed != 2*fileSize {
		t.Fatalf("bytes=%d want %d", stats.BytesReclaimed, 2*fileSize)
	}
	if elapsed < 3*time.Second {
		t.Fatalf("rate limit ineffective: completed in %v", elapsed)
	}
	for _, job := range jobs {
		if _, err := os.Stat(job.Path); !os.IsNotExist(err) {
			t.Fatalf("file %s still exists", job.Path)
		}
	}

	sc.Close()
	if err := sc.Enqueue(jobs[:1]); err != ErrScavengerClosed {
		t.Fatalf("enqueue after close: got %v", err)
	}
}

func TestScavengerEmergencyBypass(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 64, ChunkSize: 16})
	defer sc.Close()

	path := writeSST(t, dir, 7, 8192)
	sc.SetEmergency(true)

	start := time.Now()
	if err := sc.Enqueue([]ScavengeJob{{Path: path, FileNumber: 7, Size: 8192}}); err != nil {
		t.Fatalf("enqueue: %v", err)
	}
	sc.WaitIdle()

	if time.Since(start) > 500*time.Millisecond {
		t.Fatal("emergency reclaim was rate limited")
	}
	stats := sc.Stats()
	if stats.EmergencyReclaims != 1 || stats.BytesReclaimed != 8192 {
		t.Fatalf("emergency stats: %+v", stats)
	}

	// Manual clear restores normal quota behavior.
	sc.SetEmergency(false)
	if sc.IsEmergency() {
		t.Fatal("emergency flag did not clear")
	}
}

func TestScavengerHighWatermarkCallback(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{
		BytesPerSecond: 32,
		ChunkSize:      8,
		HighWatermark:  func() bool { return true },
		OnError:        func(err error) { t.Errorf("scavenger error: %v", err) },
	})
	defer sc.Close()

	path := writeSST(t, dir, 11, 1024)
	if err := sc.Enqueue([]ScavengeJob{{Path: path, FileNumber: 11, Size: 1024}}); err != nil {
		t.Fatalf("enqueue: %v", err)
	}
	sc.WaitIdle()

	if !sc.IsEmergency() || sc.Stats().EmergencyReclaims != 1 {
		t.Fatalf("watermark did not trigger emergency: %+v", sc.Stats())
	}
	if _, err := os.Stat(path); !os.IsNotExist(err) {
		t.Fatal("watermark file not reclaimed")
	}
}

func TestScavengerMissingFileNotFatal(t *testing.T) {
	dir := t.TempDir()
	sc := NewScavenger(ScavengerConfig{BytesPerSecond: 1 << 20, ChunkSize: 64})
	defer sc.Close()

	missing := filepath.Join(dir, SSTFileName(99))
	if err := sc.Enqueue([]ScavengeJob{{Path: missing, FileNumber: 99, Size: 1}}); err != nil {
		t.Fatalf("enqueue: %v", err)
	}
	sc.WaitIdle()
	if stats := sc.Stats(); stats.Completed != 1 || stats.Failed != 0 {
		t.Fatalf("missing file stats: %+v", stats)
	}
}
