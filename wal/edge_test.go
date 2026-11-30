package wal

import "testing"

func TestRecoverWithoutAnyCommit(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	// A whole transaction crashes before its commit frame.
	if _, err := w.Append(1, 0, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(2, 0, testPage(testPageSize, 2)); err != nil {
		t.Fatal(err)
	}

	info, err := w.Recover()
	if err != nil {
		t.Fatal(err)
	}
	if info.ValidFrames != 2 || info.CommitFrame != 0 || info.CommittedFrames != 0 {
		t.Fatalf("uncommitted WAL must yield empty index: %+v", info)
	}
	if len(info.PageIndex) != 0 || w.MxFrame() != 0 {
		t.Fatalf("uncommitted frames retained: index=%v mx=%d", info.PageIndex, w.MxFrame())
	}

	// The chain must restart from the header checksum and accept new frames.
	frameNo, err := w.Append(3, 1, testPage(testPageSize, 3))
	if err != nil || frameNo != 1 {
		t.Fatalf("append after empty recovery = %d, %v", frameNo, err)
	}
	again, err := w.Recover()
	if err != nil {
		t.Fatal(err)
	}
	if again.ValidFrames != 1 || again.PageIndex[3] != 1 {
		t.Fatalf("post-crash append recovery wrong: %+v", again)
	}
}

func TestRepeatedPageVersionsResolveLatest(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	w.Append(7, 0, testPage(testPageSize, 1))
	w.Append(7, 0, testPage(testPageSize, 2))
	w.Append(7, 3, testPage(testPageSize, 3))

	snap, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, testPageSize)
	if err := snap.ReadPage(7, buf); err != nil || buf[0] != 3 {
		t.Fatalf("latest version not selected: %v %x", err, buf[0])
	}
	if err := snap.EndRead(); err != nil {
		t.Fatal(err)
	}

	idx := w.PageIndex()
	if idx[7] != 3 {
		t.Fatalf("page index = %+v, want pgno 7 -> frame 3", idx)
	}
}

func TestAppendValidation(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	if _, err := w.Append(0, 1, testPage(testPageSize, 1)); err == nil {
		t.Fatal("pgno 0 must be rejected")
	}
	if _, err := w.Append(1, 1, make([]byte, 16)); err == nil {
		t.Fatal("wrong page size must be rejected")
	}
}
