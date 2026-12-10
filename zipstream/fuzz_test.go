package zipstream_test

import (
	"bytes"
	"encoding/binary"
	"hash/crc32"
	"testing"

	"formal.local/w11-3a34e05762/zipstream"
)

func fuzzSeedStream() []byte {
	var b bytes.Buffer
	name := []byte("seed.txt")
	content := []byte("fuzz-seed-payload")
	hdr := make([]byte, 30)
	binary.LittleEndian.PutUint32(hdr[0:4], 0x04034b50)
	binary.LittleEndian.PutUint16(hdr[6:8], 0x0008)
	binary.LittleEndian.PutUint16(hdr[8:10], 0)
	binary.LittleEndian.PutUint32(hdr[14:18], crc32.ChecksumIEEE(content))
	binary.LittleEndian.PutUint32(hdr[18:22], uint32(len(content)))
	binary.LittleEndian.PutUint32(hdr[22:26], uint32(len(content)))
	binary.LittleEndian.PutUint16(hdr[26:28], uint16(len(name)))
	b.Write(hdr)
	b.Write(name)
	b.Write(content)
	var desc [16]byte
	binary.LittleEndian.PutUint32(desc[0:4], 0x08074b50)
	binary.LittleEndian.PutUint32(desc[4:8], crc32.ChecksumIEEE(content))
	binary.LittleEndian.PutUint32(desc[8:12], uint32(len(content)))
	binary.LittleEndian.PutUint32(desc[12:16], uint32(len(content)))
	b.Write(desc[:])
	return b.Bytes()
}

// FuzzParserArbitraryBytes ensures malformed or adversarial byte sequences
// never panic the state machine and always surface as a normal error.
func FuzzParserArbitraryBytes(f *testing.F) {
	seed := fuzzSeedStream()
	f.Add(seed)
	f.Add(append(append([]byte(nil), seed[:20]...), 0xFF, 0xFF))
	f.Add([]byte{0x50, 0x4b, 0x03, 0x04})
	f.Fuzz(func(t *testing.T, data []byte) {
		// One-shot feed.
		p := zipstream.NewParser(zipstream.NopHandler{})
		_ = p.Feed(data)
		_ = p.Finish()

		// Fixed small-chunk feed to exercise cross-boundary reassembly.
		p2 := zipstream.NewParser(zipstream.NewCollector())
		for off := 0; off < len(data); off += 7 {
			end := off + 7
			if end > len(data) {
				end = len(data)
			}
			_ = p2.Feed(data[off:end])
		}
		_ = p2.Finish()
	})
}
