package zipstream

import (
	"bytes"
	"compress/flate"
	"encoding/binary"
	"hash/crc32"
	"testing"
)

// writeMemoryEntry appends one front-length-known entry with a signed
// descriptor to buf.
func writeMemoryEntry(t *testing.T, buf *bytes.Buffer, name string, method uint16, content []byte) {
	t.Helper()
	comp := content
	if method == 8 {
		var cb bytes.Buffer
		w, err := flate.NewWriter(&cb, flate.DefaultCompression)
		if err != nil {
			t.Fatal(err)
		}
		if _, err := w.Write(content); err != nil {
			t.Fatal(err)
		}
		if err := w.Close(); err != nil {
			t.Fatal(err)
		}
		comp = cb.Bytes()
	}
	nameB := []byte(name)
	hdr := make([]byte, 30)
	binary.LittleEndian.PutUint32(hdr[0:4], localFileSig)
	binary.LittleEndian.PutUint16(hdr[4:6], 20)
	binary.LittleEndian.PutUint16(hdr[6:8], 0x0008)
	binary.LittleEndian.PutUint16(hdr[8:10], method)
	binary.LittleEndian.PutUint32(hdr[14:18], crc32.ChecksumIEEE(content))
	binary.LittleEndian.PutUint32(hdr[18:22], uint32(len(comp)))
	binary.LittleEndian.PutUint32(hdr[22:26], uint32(len(content)))
	binary.LittleEndian.PutUint16(hdr[26:28], uint16(len(nameB)))
	binary.LittleEndian.PutUint16(hdr[28:30], 0)
	buf.Write(hdr)
	buf.Write(nameB)
	buf.Write(comp)
	var desc [16]byte
	binary.LittleEndian.PutUint32(desc[0:4], dataDescriptorSig)
	binary.LittleEndian.PutUint32(desc[4:8], crc32.ChecksumIEEE(content))
	binary.LittleEndian.PutUint32(desc[8:12], uint32(len(comp)))
	binary.LittleEndian.PutUint32(desc[12:16], uint32(len(content)))
	buf.Write(desc[:])
}

// TestResidentBufferBound feeds multi-hundred-KiB entries in 4 KiB chunks
// and asserts the parser's reusable input buffer never grows beyond the
// 64 KiB resident budget and that no payload-sized buffer is retained.
func TestResidentBufferBound(t *testing.T) {
	storeContent := make([]byte, 512<<10)
	for i := range storeContent {
		storeContent[i] = byte(i*7 + 1)
	}
	zeroContent := bytes.Repeat([]byte{0}, 1<<20)

	var archive bytes.Buffer
	writeMemoryEntry(t, &archive, "big-store.bin", 0, storeContent)
	writeMemoryEntry(t, &archive, "big-zero.txt", 8, zeroContent)
	data := archive.Bytes()

	collector := NewCollector()
	p := NewParser(collector)
	const chunk = 4 << 10
	maxBufCap := 0
	maxBufLen := 0
	for off := 0; off < len(data); off += chunk {
		end := off + chunk
		if end > len(data) {
			end = len(data)
		}
		if err := p.Feed(data[off:end]); err != nil {
			t.Fatalf("Feed at %d: %v", off, err)
		}
		if c := cap(p.buf); c > maxBufCap {
			maxBufCap = c
		}
		if l := len(p.buf); l > maxBufLen {
			maxBufLen = l
		}
	}
	if err := p.Finish(); err != nil {
		t.Fatalf("Finish: %v", err)
	}

	const budget = 64 << 10
	if maxBufCap > budget {
		t.Errorf("max parser input buffer cap = %d bytes, budget %d", maxBufCap, budget)
	}
	if maxBufLen > budget {
		t.Errorf("max parser input buffer length = %d bytes, budget %d", maxBufLen, budget)
	}
	if cap(p.decOut) != payloadOutBuf {
		t.Errorf("decompression scratch cap = %d, want %d", cap(p.decOut), payloadOutBuf)
	}
	if p.pump != nil {
		t.Errorf("pump not released after Finish")
	}
	if p.state != stHeader {
		t.Errorf("final state = %s, want stHeader", p.state.name())
	}
	recs := collector.Records()
	if len(recs) != 2 {
		t.Fatalf("records = %d, want 2", len(recs))
	}
	if !bytes.Equal(recs[0].Payload, storeContent) {
		t.Errorf("store payload round-trip mismatch: got %d bytes", len(recs[0].Payload))
	}
	if !bytes.Equal(recs[1].Payload, zeroContent) {
		t.Errorf("deflate zero payload round-trip mismatch: got %d bytes", len(recs[1].Payload))
	}
}

// TestSmallStreamOneByteBuffersStayTiny checks the one-byte feeding path
// does not accumulate payload inside the parser.
func TestSmallStreamOneByteBuffersStayTiny(t *testing.T) {
	var archive bytes.Buffer
	writeMemoryEntry(t, &archive, "tiny.txt", 0, []byte("tiny-payload"))
	data := archive.Bytes()
	p := NewParser(NopHandler{})
	for i := 0; i < len(data); i++ {
		if err := p.Feed(data[i : i+1]); err != nil {
			t.Fatalf("byte %d: %v", i, err)
		}
		if len(p.buf) > 64 {
			t.Fatalf("parser accumulated %d bytes at byte %d", len(p.buf), i)
		}
	}
	if err := p.Finish(); err != nil {
		t.Fatal(err)
	}
}
