package zipstream

import (
	"bytes"
	"compress/flate"
	"encoding/binary"
	"hash/crc32"
	"testing"
)

func writeBenchEntry(tb testing.TB, buf *bytes.Buffer, name string, method uint16, content []byte) {
	tb.Helper()
	comp := content
	if method == 8 {
		var cb bytes.Buffer
		w, err := flate.NewWriter(&cb, flate.DefaultCompression)
		if err != nil {
			tb.Fatal(err)
		}
		if _, err := w.Write(content); err != nil {
			tb.Fatal(err)
		}
		if err := w.Close(); err != nil {
			tb.Fatal(err)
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

func runBenchFeed(b *testing.B, data []byte, chunk int) {
	b.Helper()
	b.SetBytes(int64(len(data)))
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		p := NewParser(NopHandler{})
		for off := 0; off < len(data); off += chunk {
			end := off + chunk
			if end > len(data) {
				end = len(data)
			}
			if err := p.Feed(data[off:end]); err != nil {
				b.Fatal(err)
			}
		}
		if err := p.Finish(); err != nil {
			b.Fatal(err)
		}
	}
}

func BenchmarkParserStore1MiB_32KChunks(b *testing.B) {
	content := make([]byte, 1<<20)
	for i := range content {
		content[i] = byte(i * 13)
	}
	var archive bytes.Buffer
	writeBenchEntry(b, &archive, "store.bin", 0, content)
	runBenchFeed(b, archive.Bytes(), 32<<10)
}

func BenchmarkParserDeflateZeros1MiB_32KChunks(b *testing.B) {
	content := bytes.Repeat([]byte{0}, 1<<20)
	var archive bytes.Buffer
	writeBenchEntry(b, &archive, "zeros.txt", 8, content)
	runBenchFeed(b, archive.Bytes(), 32<<10)
}

func BenchmarkParserByteAtATimeSmall(b *testing.B) {
	content := bytes.Repeat([]byte("byte-at-a-time-payload-"), 200)
	var archive bytes.Buffer
	writeBenchEntry(b, &archive, "small.txt", 8, content)
	runBenchFeed(b, archive.Bytes(), 1)
}
