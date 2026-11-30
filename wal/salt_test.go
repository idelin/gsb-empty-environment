package wal

import "testing"

func TestRecoverStaleSaltFrames(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	// Pin deterministic salts so old/new generations are distinguishable and
	// the salt1 increment can be asserted without random-value ambiguity.
	w.mu.Lock()
	w.hdr.Salt1 = 0x10000000
	w.hdr.Salt2 = 0x20000000
	origHeader := w.hdr
	origHeader.Checksum1, origHeader.Checksum2 = ChecksumHeader(&origHeader)
	if err := w.writeHeaderLocked(&origHeader); err != nil {
		t.Fatal(err)
	}
	w.s0, w.s1 = origHeader.Checksum1, origHeader.Checksum2
	w.mu.Unlock()

	// Simulate WAL reuse: rotate the header salts (as a restart would), keep
	// the old frames physically on disk, then append one valid new-generation
	// frame and forge an old-salt frame after it.
	w.mu.Lock()
	oldSalt1, oldSalt2 := w.hdr.Salt1, w.hdr.Salt2
	w.hdr.Salt1++
	w.hdr.Salt2 ^= 0xdeadbeef
	newHeader := w.hdr
	newHeader.Checksum1, newHeader.Checksum2 = ChecksumHeader(&newHeader)
	if err := w.writeHeaderLocked(&newHeader); err != nil {
		t.Fatal(err)
	}
	w.s0, w.s1 = newHeader.Checksum1, newHeader.Checksum2
	w.mu.Unlock()

	// Two valid frames of the new generation, the second one commits.
	if _, err := w.Append(1, 0, testPage(testPageSize, 1)); err != nil {
		t.Fatal(err)
	}
	newFrame, err := w.Append(2, 1, testPage(testPageSize, 2))
	if err != nil || newFrame != 2 {
		t.Fatalf("new generation frame = %d, %v", newFrame, err)
	}

	stale := FrameHeader{PageNo: 9, DBSize: 9, Salt1: oldSalt1, Salt2: oldSalt2}
	stale.Checksum1, stale.Checksum2 = frameChecksum(false, &stale,
		testPage(testPageSize, 9), 0, 0)
	staleBuf, _ := stale.MarshalBinary()
	off := int64(HeaderSize) + int64(w.MxFrame())*int64(FrameHdrSize+testPageSize)
	if _, err := w.f.WriteAt(staleBuf, off); err != nil {
		t.Fatal(err)
	}
	if _, err := w.f.WriteAt(testPage(testPageSize, 9), off+FrameHdrSize); err != nil {
		t.Fatal(err)
	}

	info, err := w.Recover()
	if err != nil {
		t.Fatalf("recovery should ignore stale tail, got %v", err)
	}
	if info.StoppedAt != 3 || info.StopReason != "salt mismatch" {
		t.Fatalf("recovery did not stop on stale salt: %+v", info)
	}
	if info.ValidFrames != 2 || info.CommittedFrames != 2 {
		t.Fatalf("stale frames counted: %+v", info)
	}
	if _, ok := info.PageIndex[9]; ok {
		t.Fatal("stale-salt page 9 leaked into index")
	}
	if info.Header.Salt1 != origHeader.Salt1+1 {
		t.Fatal("recovered header salts wrong")
	}

	// Reopening the file must produce the same result.
	path := w.path
	w.Close()
	reopened, err := Open(path, newMemDB(testPageSize), WithMagic(WALMagicBE))
	if err != nil {
		t.Fatal(err)
	}
	if reopened.MxFrame() != 2 {
		t.Fatalf("reopened mxFrame = %d, want 2", reopened.MxFrame())
	}
}

func TestHeaderChecksumRejectsTamperedHeader(t *testing.T) {
	w, _ := openTestWAL(t, WALMagicBE)
	if _, err := w.f.WriteAt([]byte{0xff}, int64(HeaderSize-1)); err != nil {
		t.Fatal(err)
	}
	if _, err := w.Recover(); err == nil {
		t.Fatal("tampered header checksum must be rejected")
	}
}
