package wal

import (
	"errors"
	"os"
	"testing"
)

func buildCommittedWAL(t *testing.T, w *WAL, frames int) {
	t.Helper()
	for i := 1; i <= frames; i++ {
		dbSize := uint32(0)
		if i == frames {
			dbSize = uint32(frames)
		}
		if _, err := w.Append(uint32(i), dbSize, testPage(testPageSize, byte(i))); err != nil {
			t.Fatalf("Append %d: %v", i, err)
		}
	}
}

func TestCheckpointPassiveProgress(t *testing.T) {
	w, db := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 5)

	snap, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	if snap.MxFrame() != 5 {
		t.Fatalf("snapshot boundary = %d", snap.MxFrame())
	}
	// Pin a distinct reader at frame 2 to constrain mxSafeFrame. Use a slot
	// other than the one already held by snap (which is slot 0).
	w.mu.Lock()
	w.slots[1] = readSlot{mxFrame: 2, refcount: 1}
	w.mu.Unlock()

	res, err := w.Checkpoint(Passive)
	if err != nil {
		t.Fatalf("PASSIVE must never block: %v", err)
	}
	if res.MxFrame != 5 || res.MxSafeFrame != 2 {
		t.Fatalf("unexpected bounds: %+v", res)
	}
	if res.Checkpointed != 2 || res.TotalCheckpointed != 2 {
		t.Fatalf("PASSIVE progress = %+v, want 2 frames", res)
	}
	if !db.equalPage(2, testPage(testPageSize, 2)) {
		t.Fatal("frame 2 not copied to main DB")
	}
	if db.equalPage(3, testPage(testPageSize, 3)) {
		t.Fatal("frame 3 copied despite reader bound")
	}

	w.mu.Lock()
	w.slots[1] = readSlot{}
	w.mu.Unlock()
	if err := snap.EndRead(); err != nil {
		t.Fatal(err)
	}
	res, err = w.Checkpoint(Passive)
	if err != nil {
		t.Fatal(err)
	}
	if res.Checkpointed != 3 || res.TotalCheckpointed != 5 {
		t.Fatalf("second PASSIVE run = %+v", res)
	}
	if db.PageCount() != 5 {
		t.Fatalf("commit dbSize not applied: pages = %d", db.PageCount())
	}
}

func TestCheckpointFullBusyThenSuccess(t *testing.T) {
	w, db := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 4)

	w.mu.Lock()
	w.slots[1] = readSlot{mxFrame: 2, refcount: 1}
	w.mu.Unlock()

	res, err := w.Checkpoint(Full)
	if !errors.Is(err, ErrCheckpointBusy) || !res.Busy {
		t.Fatalf("FULL with blocking reader: err=%v res=%+v", err, res)
	}
	if res.Checkpointed != 2 {
		t.Fatalf("FULL should still copy safe prefix: %+v", res)
	}
	if !db.equalPage(2, testPage(testPageSize, 2)) {
		t.Fatal("safe prefix not copied on busy FULL")
	}

	w.mu.Lock()
	w.slots[1] = readSlot{}
	w.mu.Unlock()
	res, err = w.Checkpoint(Full)
	if err != nil {
		t.Fatalf("FULL after reader gone: %v", err)
	}
	if res.Busy || res.Restarted || res.TotalCheckpointed != 4 {
		t.Fatalf("FULL result wrong: %+v", res)
	}
	if w.MxFrame() != 4 {
		t.Fatal("FULL must not reset the WAL")
	}
}

func TestCheckpointRestartRotatesSalt(t *testing.T) {
	w, db := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 3)
	before := w.Header()

	res, err := w.Checkpoint(Restart)
	if err != nil {
		t.Fatalf("RESTART: %v", err)
	}
	if !res.Restarted || res.Truncated {
		t.Fatalf("RESTART flags wrong: %+v", res)
	}
	after := w.Header()
	if after.Salt1 != before.Salt1+1 {
		t.Fatalf("salt1 = %08x, want %08x", after.Salt1, before.Salt1+1)
	}
	if after.Salt2 == before.Salt2 {
		t.Fatal("salt2 was not regenerated")
	}
	if after.CheckpointSeq != before.CheckpointSeq+1 {
		t.Fatalf("checkpoint seq = %d, want %d", after.CheckpointSeq, before.CheckpointSeq+1)
	}
	if w.MxFrame() != 0 {
		t.Fatal("write cursor not reset")
	}
	if !db.equalPage(3, testPage(testPageSize, 3)) {
		t.Fatal("pages missing from main DB after restart")
	}

	frameNo, err := w.Append(7, 1, testPage(testPageSize, 0x77))
	if err != nil || frameNo != 1 {
		t.Fatalf("post-restart append = %d, %v", frameNo, err)
	}
	info, err := w.Recover()
	if err != nil {
		t.Fatalf("post-restart recovery: %v", err)
	}
	if info.ValidFrames != 1 || info.Header.Salt1 != after.Salt1 {
		t.Fatalf("post-restart recovery wrong: %+v", info)
	}
}

func TestCheckpointRestartBlockedByReader(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 3)
	w.mu.Lock()
	w.slots[0] = readSlot{mxFrame: 1, refcount: 1}
	w.mu.Unlock()

	before := w.Header()
	res, err := w.Checkpoint(Restart)
	if !errors.Is(err, ErrCheckpointBusy) {
		t.Fatalf("RESTART should be busy, got %v", err)
	}
	if res.Restarted {
		t.Fatal("RESTART happened while a reader blocked it")
	}
	if w.Header().Salt1 != before.Salt1 {
		t.Fatal("salts rotated despite blocked restart")
	}
}

func TestCheckpointTruncateEmptiesFile(t *testing.T) {
	w, db := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 3)
	before := w.Header()

	res, err := w.Checkpoint(Truncate)
	if err != nil {
		t.Fatalf("TRUNCATE: %v", err)
	}
	if !res.Restarted || !res.Truncated {
		t.Fatalf("TRUNCATE flags wrong: %+v", res)
	}
	st, err := os.Stat(w.path)
	if err != nil {
		t.Fatal(err)
	}
	if st.Size() != 0 {
		t.Fatalf("WAL size = %d, want 0", st.Size())
	}
	if w.MxFrame() != 0 {
		t.Fatal("mxFrame not reset after truncate")
	}
	if w.Header().Salt1 != before.Salt1+1 {
		t.Fatal("salt1 not incremented on truncate")
	}
	for i := uint32(1); i <= 3; i++ {
		if !db.equalPage(i, testPage(testPageSize, byte(i))) {
			t.Fatalf("page %d missing from main DB", i)
		}
	}

	if _, err := w.Append(8, 1, testPage(testPageSize, 0x88)); err != nil {
		t.Fatalf("append after truncate: %v", err)
	}
	info, err := RecoverFile(w.path)
	if err != nil {
		t.Fatal(err)
	}
	if info.CommittedFrames != 1 || info.PageIndex[8] != 1 {
		t.Fatalf("recovery after truncate wrong: %+v", info)
	}
}

func TestRecoverEmptyTruncatedFile(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	buildCommittedWAL(t, w, 2)
	if _, err := w.Checkpoint(Truncate); err != nil {
		t.Fatal(err)
	}
	if _, err := RecoverFile(w.path); err == nil {
		t.Fatal("recovering a zero-byte WAL must report a bad header")
	}
}

func TestCheckpointModeNames(t *testing.T) {
	cases := map[CheckpointMode]string{
		Passive:  "PASSIVE",
		Full:     "FULL",
		Restart:  "RESTART",
		Truncate: "TRUNCATE",
	}
	for mode, want := range cases {
		if mode.String() != want {
			t.Fatalf("mode %d = %q, want %q", mode, mode.String(), want)
		}
	}
}
