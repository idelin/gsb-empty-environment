package wal

import (
	"errors"
	"os"
	"path/filepath"
	"testing"
)

const testPageSize = uint32(512)

func openTestWAL(t *testing.T, magic uint32) (*WAL, *memDB) {
	t.Helper()
	dir := t.TempDir()
	db := newMemDB(testPageSize)
	w, err := Open(filepath.Join(dir, "test-wal"), db,
		WithPageSize(testPageSize), WithMagic(magic))
	if err != nil {
		t.Fatalf("Open: %v", err)
	}
	t.Cleanup(func() { w.Close() })
	return w, db
}

func magicName(magic uint32) string {
	if magic == WALMagicLE {
		return "little-endian"
	}
	return "big-endian"
}

func TestAppendAndChecksumChain(t *testing.T) {
	for _, magic := range []uint32{WALMagicLE, WALMagicBE} {
		magic := magic
		t.Run(magicName(magic), func(t *testing.T) {
			w, _ := openTestWAL(t, magic)
			p1 := testPage(testPageSize, 0xa)
			f1, err := w.Append(1, 0, p1)
			if err != nil || f1 != 1 {
				t.Fatalf("first frame = %d, %v", f1, err)
			}
			p2 := testPage(testPageSize, 0xb)
			f2, err := w.Append(2, 2, p2)
			if err != nil || f2 != 2 {
				t.Fatalf("second frame = %d, %v", f2, err)
			}
			if w.MxFrame() != 2 {
				t.Fatalf("mxFrame = %d, want 2", w.MxFrame())
			}

			info, err := w.Recover()
			if err != nil {
				t.Fatalf("Recover: %v", err)
			}
			if info.ValidFrames != 2 || info.CommitFrame != 2 || info.CommittedFrames != 2 {
				t.Fatalf("unexpected recovery info: %+v", info)
			}
			if info.PageIndex[1] != 1 || info.PageIndex[2] != 2 {
				t.Fatalf("page index wrong: %+v", info.PageIndex)
			}

			path := w.path
			w.Close()
			db := newMemDB(testPageSize)
			w2, err := Open(path, db, WithMagic(magic))
			if err != nil {
				t.Fatalf("reopen: %v", err)
			}
			if w2.MxFrame() != 2 {
				t.Fatalf("reopened mxFrame = %d", w2.MxFrame())
			}
			snap, err := w2.BeginRead()
			if err != nil {
				t.Fatal(err)
			}
			buf := make([]byte, testPageSize)
			if err := snap.ReadPage(1, buf); err != nil || buf[0] != 0xa {
				t.Fatalf("page 1 after reopen: %v byte=%x", err, buf[0])
			}
			if err := snap.EndRead(); err != nil {
				t.Fatal(err)
			}
		})
	}
}

func TestRecoverUncommittedTailDropped(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	if _, err := w.Append(1, 0, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(2, 2, testPage(testPageSize, 2)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(3, 0, testPage(testPageSize, 3)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(1, 0, testPage(testPageSize, 4)); err != nil {
		t.Fatal(err)
	}

	info, err := w.Recover()
	if err != nil {
		t.Fatal(err)
	}
	if info.ValidFrames != 4 {
		t.Fatalf("ValidFrames = %d, want 4", info.ValidFrames)
	}
	if info.CommitFrame != 2 || info.CommittedFrames != 2 {
		t.Fatalf("tail not truncated: %+v", info)
	}
	if _, ok := info.PageIndex[3]; ok {
		t.Fatal("uncommitted page 3 leaked into index")
	}
	if info.PageIndex[1] != 1 {
		t.Fatalf("page 1 index = %d, want 1 (frame 4 tail discarded)", info.PageIndex[1])
	}

	frameNo, err := w.Append(4, 1, testPage(testPageSize, 5))
	if err != nil {
		t.Fatal(err)
	}
	if frameNo != 3 {
		t.Fatalf("new frame number = %d, want 3 after tail truncation", frameNo)
	}
	again, err := w.Recover()
	if err != nil {
		t.Fatal(err)
	}
	if again.CommittedFrames != 3 || again.PageIndex[4] != 3 {
		t.Fatalf("post-append recovery wrong: %+v", again)
	}
}

func TestRecoverChecksumBreak(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicLE)
	if _, err := w.Append(1, 1, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Append(2, 2, testPage(testPageSize, 2)); err != nil {
		t.Fatal(err)
	}

	off := int64(HeaderSize) + FrameHdrSize
	if _, err := w.f.WriteAt([]byte{0xff}, off); err != nil {
		t.Fatal(err)
	}
	info, err := w.Recover()
	if err != nil {
		t.Fatalf("corruption must truncate, not error: %v", err)
	}
	if info.StoppedAt != 1 || info.StopReason != "checksum mismatch" {
		t.Fatalf("recovery did not break on frame 1: %+v", info)
	}
	if info.ValidFrames != 0 || info.CommittedFrames != 0 {
		t.Fatalf("frames after checksum break must be discarded: %+v", info)
	}
}

func TestRecoverFileStandalone(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	if _, err := w.Append(1, 1, testPage(testPageSize, 7)); err != nil {
		t.Fatal(err)
	}
	info, err := RecoverFile(w.path)
	if err != nil {
		t.Fatal(err)
	}
	if info.CommittedFrames != 1 || info.PageIndex[1] != 1 {
		t.Fatalf("RecoverFile wrong: %+v", info)
	}

	_, err = RecoverFile(filepath.Join(t.TempDir(), "missing"))
	if !errors.Is(err, os.ErrNotExist) {
		t.Fatalf("missing file error = %v", err)
	}
}
