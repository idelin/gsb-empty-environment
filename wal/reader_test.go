package wal

import (
	"bytes"
	"errors"
	"math"
	"testing"
)

// beginReadAt opens a snapshot pinned at an explicit mxFrame by registering a
// dedicated read-mark slot; it models a reader that started at that frame.
func (w *WAL) beginReadAt(mxFrame uint32) (*Snapshot, error) {
	w.mu.Lock()
	defer w.mu.Unlock()
	for i := range w.slots {
		if w.slots[i].refcount == 0 {
			w.slots[i] = readSlot{mxFrame: mxFrame, refcount: 1}
			return &Snapshot{wal: w, slot: i, mxFrame: mxFrame, epoch: w.epoch}, nil
		}
	}
	return nil, ErrNoReadMark
}

func TestReadMarkSlotsAndMxSafeFrame(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)

	var snaps []*Snapshot
	for i := uint32(1); i <= ReadMarkCount; i++ {
		if _, err := w.Append(i, i, testPage(testPageSize, byte(i))); err != nil {
			t.Fatal(err)
		}
		// Hold every earlier snapshot open so BeginRead at the new mxFrame
		// cannot share an existing slot and must allocate a fresh one.
		snap, err := w.beginReadAt(i)
		if err != nil {
			t.Fatalf("BeginRead %d: %v", i, err)
		}
		if snap.MxFrame() != i {
			t.Fatalf("snapshot %d mxFrame = %d", i, snap.MxFrame())
		}
		snaps = append(snaps, snap)
	}

	marks := w.ReadMarks()
	seen := 0
	for _, m := range marks {
		if m != 0 {
			seen++
		}
	}
	if seen != ReadMarkCount {
		t.Fatalf("occupied slots = %d, want %d (marks %v)", seen, ReadMarkCount, marks)
	}
	if safe := w.MxSafeFrame(); safe != 1 {
		t.Fatalf("mxSafeFrame = %d, want oldest reader boundary 1", safe)
	}

	// A reader at the current mxFrame correctly shares slot 5; a reader that
	// needs a distinct new boundary cannot be placed anywhere.
	if _, err := w.beginReadAt(6); !errors.Is(err, ErrNoReadMark) {
		t.Fatalf("sixth distinct reader error = %v, want ErrNoReadMark", err)
	}
	if shared, err := w.BeginRead(); err != nil || shared.Slot() != snaps[4].Slot() {
		t.Fatalf("same-boundary reader should share slot: %v %+v", err, shared)
	} else {
		shared.EndRead()
	}

	// Releasing the oldest reader advances the safe bound to frame 2.
	if err := snaps[0].EndRead(); err != nil {
		t.Fatal(err)
	}
	if safe := w.MxSafeFrame(); safe != 2 {
		t.Fatalf("mxSafeFrame after release = %d, want 2", safe)
	}
	for _, s := range snaps[1:] {
		if err := s.EndRead(); err != nil {
			t.Fatal(err)
		}
	}
	if safe := w.MxSafeFrame(); safe != math.MaxUint32 {
		t.Fatalf("mxSafeFrame with no readers = %d", safe)
	}
}

func TestReadMarkSlotSharing(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	if _, err := w.Append(1, 1, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}
	s1, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	s2, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	if s1.Slot() != s2.Slot() {
		t.Fatalf("same-boundary snapshots used different slots: %d vs %d", s1.Slot(), s2.Slot())
	}
	if w.slots[s1.Slot()].refcount != 2 {
		t.Fatal("shared slot refcount not 2")
	}
	if err := s1.EndRead(); err != nil {
		t.Fatal(err)
	}
	if w.slots[s2.Slot()].refcount != 1 {
		t.Fatal("slot released while a reader still holds it")
	}
	if err := s2.EndRead(); err != nil {
		t.Fatal(err)
	}
	if w.slots[s1.Slot()].refcount != 0 || w.ReadMarks()[s1.Slot()] != 0 {
		t.Fatal("slot not cleared after final release")
	}

	// With no frames, no slot is consumed.
	w2, _ := openTestWAL(t, WALMagicBE)
	empty, err := w2.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	if empty.Slot() != -1 {
		t.Fatalf("empty-WAL snapshot consumed slot %d", empty.Slot())
	}
	if err := empty.EndRead(); err != nil {
		t.Fatal(err)
	}
}

func TestSnapshotVersionsAndDBFallback(t *testing.T) {
	w, db := openTestWAL(t, WALMagicBE)
	seed := testPage(testPageSize, 0x50)
	if err := db.WritePage(5, seed); err != nil {
		t.Fatal(err)
	}

	w.Append(1, 0, testPage(testPageSize, 0x11))
	w.Append(2, 2, testPage(testPageSize, 0x21))

	snapA, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}

	w.Append(1, 0, testPage(testPageSize, 0x12))
	w.Append(1, 2, testPage(testPageSize, 0x13))

	snapB, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}

	buf := make([]byte, testPageSize)
	if err := snapA.ReadPage(1, buf); err != nil || buf[0] != 0x11 {
		t.Fatalf("snapshot A sees wrong page 1: %v %x", err, buf[0])
	}
	if err := snapB.ReadPage(1, buf); err != nil || buf[0] != 0x13 {
		t.Fatalf("snapshot B sees wrong page 1: %v %x", err, buf[0])
	}
	if err := snapA.ReadPage(2, buf); err != nil || buf[0] != 0x21 {
		t.Fatalf("snapshot A page 2 wrong: %v", err)
	}
	if err := snapB.ReadPage(5, buf); err != nil || !bytes.Equal(buf, seed) {
		t.Fatalf("main DB fallback failed: %v", err)
	}
	if err := snapB.ReadPage(99, buf); !errors.Is(err, ErrPageNotFound) {
		t.Fatalf("missing page error = %v", err)
	}
	if err := snapA.EndRead(); err != nil {
		t.Fatal(err)
	}
	if err := snapB.EndRead(); err != nil {
		t.Fatal(err)
	}
}

func TestSnapshotInvalidatedAfterRestart(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	w.Append(1, 1, testPage(testPageSize, 1))
	snap, err := w.BeginRead()
	if err != nil {
		t.Fatal(err)
	}
	snap.EndRead()
	if _, err := w.Checkpoint(Restart); err != nil {
		t.Fatal(err)
	}
	buf := make([]byte, testPageSize)
	if err := snap.ReadPage(1, buf); !errors.Is(err, ErrSnapshotStale) {
		t.Fatalf("stale snapshot error = %v", err)
	}
}
