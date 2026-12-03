package superversion

import (
	"bytes"
	"encoding/binary"
	"errors"
	"hash/crc32"
	"io"
	"os"
	"path/filepath"
	"testing"
)

func TestVersionEditRoundTrip(t *testing.T) {
	original := VersionEdit{
		Sequence:     42,
		PrevSequence: 41,
		AddedFiles: []FileMetadata{
			{FileNumber: 7, Size: 1 << 20},
			{FileNumber: 99, Size: 4096},
		},
		DeletedFiles: []uint64{3, 5},
	}
	frame := original.encodedFrame()
	decoded, err := decodeVersionEditFrame(frame)
	if err != nil {
		t.Fatalf("decode: %v", err)
	}
	if decoded.Sequence != original.Sequence || decoded.PrevSequence != original.PrevSequence {
		t.Fatalf("sequence mismatch: %+v", decoded)
	}
	if len(decoded.AddedFiles) != 2 || decoded.AddedFiles[1].FileNumber != 99 || decoded.AddedFiles[1].Size != 4096 {
		t.Fatalf("added files mismatch: %+v", decoded.AddedFiles)
	}
	if len(decoded.DeletedFiles) != 2 || decoded.DeletedFiles[0] != 3 || decoded.DeletedFiles[1] != 5 {
		t.Fatalf("deleted files mismatch: %+v", decoded.DeletedFiles)
	}
}

func TestVersionEditCorruption(t *testing.T) {
	frame := (VersionEdit{Sequence: 1, AddedFiles: []FileMetadata{{FileNumber: 1, Size: 10}}}).encodedFrame()

	badMagic := append([]byte(nil), frame...)
	copy(badMagic[:4], "XXXX")
	if _, err := decodeVersionEditFrame(badMagic); !errors.Is(err, ErrCorruptManifest) {
		t.Fatalf("bad magic: got %v", err)
	}

	badCRC := append([]byte(nil), frame...)
	badCRC[len(badCRC)-1] ^= 0xFF
	if _, err := decodeVersionEditFrame(badCRC); !errors.Is(err, ErrCorruptManifest) {
		t.Fatalf("bad crc: got %v", err)
	}

	if _, err := decodeVersionEditFrame(frame[:len(frame)-2]); !errors.Is(err, ErrCorruptManifest) {
		t.Fatalf("short frame: got %v", err)
	}

	payloadOnly := frame[editHeaderLen : len(frame)-editCRCLen]
	tampered := append([]byte(nil), frame...)
	tampered[editHeaderLen] = 99
	// Recompute checksum so payload validation (not CRC) must reject it.
	crc := crc32.Checksum(tampered[editHeaderLen:editHeaderLen+len(payloadOnly)], crcTable)
	binary.BigEndian.PutUint32(tampered[editHeaderLen+len(payloadOnly):], crc)
	if _, err := decodeVersionEditFrame(tampered); !errors.Is(err, ErrCorruptManifest) {
		t.Fatalf("bad payload version: got %v", err)
	}
}

func TestReadEditFramesTornTail(t *testing.T) {
	good1 := (VersionEdit{Sequence: 1}).encodedFrame()
	good2 := (VersionEdit{Sequence: 2}).encodedFrame()

	var buf bytes.Buffer
	buf.Write(good1)
	buf.Write(good2)
	torn := append([]byte(nil), good2...)
	buf.Write(torn[:len(torn)/2]) // crash mid-append

	edits, validLen, err := readEditFrames(bytes.NewReader(buf.Bytes()))
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	if len(edits) != 2 || edits[1].Sequence != 2 {
		t.Fatalf("replayed edits: %+v", edits)
	}
	wantValid := int64(len(good1) + len(good2))
	if validLen != wantValid {
		t.Fatalf("validLen=%d want %d", validLen, wantValid)
	}

	// A fully valid stream reports its full length and EOF.
	edits, validLen, err = readEditFrames(bytes.NewReader(append(good1, good2...)))
	if err != nil || len(edits) != 2 || validLen != int64(len(good1)+len(good2)) {
		t.Fatalf("clean stream: edits=%d len=%d err=%v", len(edits), validLen, err)
	}

	// Hard I/O errors still propagate.
	if _, _, err := readEditFrames(errReader{}); !errors.Is(err, errBoom) {
		t.Fatalf("io error propagation: got %v", err)
	}
}

func TestOpenTruncatesTornManifest(t *testing.T) {
	dir := t.TempDir()

	first, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("open: %v", err)
	}
	num, err := first.AllocateFileNumber()
	if err != nil {
		t.Fatalf("alloc: %v", err)
	}
	writeSST(t, dir, num, 16)
	if err := first.FinishWrite(num); err != nil {
		t.Fatalf("finish: %v", err)
	}
	if _, err := first.Install(VersionEdit{AddedFiles: []FileMetadata{{FileNumber: num, Size: 16}}}); err != nil {
		t.Fatalf("install: %v", err)
	}
	if err := first.Close(); err != nil {
		t.Fatalf("close: %v", err)
	}

	manifest := filepath.Join(dir, ManifestName)
	info, err := os.Stat(manifest)
	if err != nil {
		t.Fatalf("stat: %v", err)
	}
	cleanSize := info.Size()

	f, err := os.OpenFile(manifest, os.O_WRONLY|os.O_APPEND, 0o644)
	if err != nil {
		t.Fatalf("open manifest: %v", err)
	}
	if _, err := f.Write([]byte("VEDIpartial-torn-bytes")); err != nil {
		t.Fatalf("append torn: %v", err)
	}
	if err := f.Close(); err != nil {
		t.Fatalf("close manifest: %v", err)
	}

	reopened, err := Open(Config{Directory: dir})
	if err != nil {
		t.Fatalf("reopen after crash: %v", err)
	}
	defer reopened.Close()

	info, _ = os.Stat(manifest)
	if info.Size() != cleanSize {
		t.Fatalf("manifest size=%d want %d", info.Size(), cleanSize)
	}
	sv := reopened.Current()
	defer sv.Unref()
	if sv.Sequence() != 1 {
		t.Fatalf("sequence after replay: %d", sv.Sequence())
	}
	if _, ok := sv.Lookup(num); !ok {
		t.Fatalf("committed file %d missing after replay", num)
	}
}

type errReader struct{}

var errBoom = errors.New("boom")

func (errReader) Read(p []byte) (int, error) { return 0, errBoom }

var _ io.Reader = errReader{}
