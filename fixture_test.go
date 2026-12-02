package chm

import (
	"encoding/binary"
	"testing"
)

// ---- little-endian writers used by the synthetic image builder ----

func putU16(b []byte, off int, v uint16) { binary.LittleEndian.PutUint16(b[off:off+2], v) }
func putU32(b []byte, off int, v uint32) { binary.LittleEndian.PutUint32(b[off:off+4], v) }
func putU64(b []byte, off int, v uint64) { binary.LittleEndian.PutUint64(b[off:off+8], v) }

func chunkRefWire(ref int64) uint32 {
	if ref < 0 {
		return nilChunk
	}
	return uint32(ref)
}

// pmglRecord encodes one PMGL directory entry:
// ENCINT(nameLen) + name + ENCINT(section) + ENCINT(offset) + ENCINT(length).
func pmglRecord(name string, section, offset, length uint64) []byte {
	return pmglRecordBytes([]byte(name), section, offset, length)
}

func pmglRecordBytes(name []byte, section, offset, length uint64) []byte {
	var rec []byte
	rec = append(rec, encodeEncint(uint64(len(name)))...)
	rec = append(rec, name...)
	rec = append(rec, encodeEncint(section)...)
	rec = append(rec, encodeEncint(offset)...)
	rec = append(rec, encodeEncint(length)...)
	return rec
}

// pmgiRecord encodes one PMGI index entry: ENCINT(nameLen) + name + ENCINT(targetChunk).
func pmgiRecord(name string, target int64) []byte {
	var rec []byte
	nb := []byte(name)
	rec = append(rec, encodeEncint(uint64(len(nb)))...)
	rec = append(rec, nb...)
	rec = append(rec, encodeEncint(uint64(target))...)
	return rec
}

// buildDirectoryChunk assembles a PMGL/PMGI chunk of exactly cs bytes with
// the 20-byte header, the supplied opaque record bytes and a canonical
// trailing QuickRef table (uint16 checkpoint offsets anchored at chunk end).
func buildDirectoryChunk(t *testing.T, magic string, cs uint32, density uint32, prev, next int64, records [][]byte) []byte {
	t.Helper()
	if cs < chunkHeaderSize {
		t.Fatalf("chunk size %d too small for header", cs)
	}
	chunk := make([]byte, cs)
	copy(chunk[offChunkMagic:offChunkMagic+4], magic)
	putU32(chunk, offChunkReserved, 0)
	putU32(chunk, offChunkPrev, chunkRefWire(prev))
	putU32(chunk, offChunkNext, chunkRefWire(next))

	pos := offChunkEntries
	recordStarts := make([]int, 0, len(records))
	for _, rec := range records {
		recordStarts = append(recordStarts, pos)
		if pos+len(rec) > int(cs) {
			t.Fatalf("records overflow chunk: pos=%d recLen=%d cs=%d", pos, len(rec), cs)
		}
		copy(chunk[pos:pos+len(rec)], rec)
		pos += len(rec)
	}
	entryEnd := pos

	indices := quickRefCheckpointIndices(len(records), density)
	qrBytes := 2 * len(indices)
	qrStart := int(cs) - qrBytes
	if qrStart < entryEnd {
		t.Fatalf("quickref table overlaps entries: qrStart=%d entryEnd=%d cs=%d", qrStart, entryEnd, cs)
	}
	for j, idx := range indices {
		off := recordStarts[idx]
		if off > 0xffff {
			t.Fatalf("quickref offset %d does not fit uint16", off)
		}
		putU16(chunk, qrStart+2*j, uint16(off))
	}
	// tail length = everything after the entry records (free space + quickref).
	putU32(chunk, offChunkTailLen, uint32(int(cs)-entryEnd))
	return chunk
}

// builtImage is an assembled synthetic CHM with patch points.
type builtImage struct {
	data       []byte
	itsfOff    int
	hs0Off     int
	itspOff    int
	chunkBase  int
	chunkSize  uint32
	numChunks  int
	contentOff int
	streams    map[string][2]int // name -> [section-relative offset, length]
}

func (img *builtImage) chunkOff(index int) int {
	return img.chunkBase + index*int(img.chunkSize)
}

func (img *builtImage) patchU32(absOff int, v uint32) { putU32(img.data, absOff, v) }
func (img *builtImage) patchU64(absOff int, v uint64) { putU64(img.data, absOff, v) }

// streamAbs returns the absolute [start,end) range of a Section 0 stream.
func (img *builtImage) streamAbs(name string) (int, int) {
	r, ok := img.streams[name]
	if !ok {
		panic("unknown stream " + name)
	}
	start := img.contentOff + r[0]
	return start, start + r[1]
}

// assembleConfig describes a low-level CHM image assembly.
type assembleConfig struct {
	chunkSize uint32
	density   uint32
	depth     uint32
	root      int64
	first     int64
	last      int64
	langID    uint32
	chunks    [][]byte // slot chunks; len == num_chunks
	slack     []byte   // bytes placed between directory area and Content Section 0
	content   []byte   // Content Section 0 bytes
}

// assembleCHM lays out the fixed ITSF/HS0/ITSP headers and the chunk array
// using the offsets required by the ITSF v3 specification.
func assembleCHM(t *testing.T, cfg assembleConfig) *builtImage {
	t.Helper()
	cs := cfg.chunkSize
	if cs == 0 {
		cs = 4096
	}
	numChunks := len(cfg.chunks)
	hs0Off := itsfHeaderSize
	hs0Len := uint64(headerSection0Len)
	hs1Off := uint64(hs0Off + headerSection0Len)
	itspOff := int(hs1Off)
	chunkBase := itspOff + itspHeaderSize
	dirEnd := chunkBase + numChunks*int(cs)
	contentOff := dirEnd + len(cfg.slack)
	total := contentOff + len(cfg.content)

	img := &builtImage{
		data:       make([]byte, total),
		itsfOff:    0,
		hs0Off:     hs0Off,
		itspOff:    itspOff,
		chunkBase:  chunkBase,
		chunkSize:  cs,
		numChunks:  numChunks,
		contentOff: contentOff,
		streams:    map[string][2]int{},
	}
	buf := img.data

	// ---- ITSF main header (96 bytes) ----
	copy(buf[offItsfMagic:offItsfMagic+4], magicITSF)
	putU32(buf, offItsfVersion, 3)
	putU32(buf, offItsfHeaderLength, itsfHeaderSize)
	putU32(buf, offItsfUnknown1, 1)
	putU32(buf, offItsfTimestamp, 0x12345678)
	putU32(buf, offItsfLanguageID, 0x0409)
	copy(buf[offItsfGUID:offItsfGUID+16], []byte{
		0x10, 0xFD, 0x01, 0x7C, 0xAA, 0x7B, 0xD0, 0x11,
		0x9E, 0x0C, 0x00, 0xA0, 0xC9, 0x22, 0xE6, 0xEC,
	})
	putU64(buf, offItsfHS0Offset, uint64(hs0Off))
	putU64(buf, offItsfHS0Length, hs0Len)
	putU64(buf, offItsfHS1Offset, hs1Off)
	putU64(buf, offItsfHS1Length, uint64(itspHeaderSize)+uint64(numChunks)*uint64(cs))
	putU64(buf, offItsfContentOffset, uint64(contentOff))

	// ---- Header Section 0 (24 bytes) ----
	putU32(buf, hs0Off+0x00, 0)
	putU32(buf, hs0Off+0x04, 1)
	putU64(buf, hs0Off+offHS0FileSize, uint64(total)) // patched value is already final
	putU32(buf, hs0Off+0x10, 0)
	putU32(buf, hs0Off+0x14, 0)

	// ---- ITSP directory header (84 bytes) ----
	copy(buf[itspOff+offItspMagic:itspOff+offItspMagic+4], magicITSP)
	putU32(buf, itspOff+offItspVersion, 1)
	putU32(buf, itspOff+offItspHeaderLength, itspHeaderSize)
	putU32(buf, itspOff+offItspUnknown1, 0x0A)
	putU32(buf, itspOff+offItspChunkSize, cs)
	putU32(buf, itspOff+offItspDensity, cfg.density)
	depth := cfg.depth
	if depth == 0 {
		depth = 1
	}
	putU32(buf, itspOff+offItspDepth, depth)
	putU32(buf, itspOff+offItspRootChunk, chunkRefWire(cfg.root))
	putU32(buf, itspOff+offItspFirstPMGL, chunkRefWire(cfg.first))
	putU32(buf, itspOff+offItspLastPMGL, chunkRefWire(cfg.last))
	putU32(buf, itspOff+offItspNumChunks, uint32(numChunks))
	lang := cfg.langID
	if lang == 0 {
		lang = 0x0409
	}
	putU32(buf, itspOff+offItspLanguageID, lang)
	// ITSP GUID {5D02926A-212E-11D0-9DF9-00A0C922E6EC} in mixed-endian bytes.
	copy(buf[itspOff+offItspGUID:itspOff+offItspGUID+16], []byte{
		0x6A, 0x92, 0x02, 0x5D, 0x2E, 0x21, 0xD0, 0x11,
		0x9D, 0xF9, 0x00, 0xA0, 0xC9, 0x22, 0xE6, 0xEC,
	})
	putU32(buf, itspOff+0x44, itspHeaderSize) // LengthAgain

	// ---- chunk slots ----
	for i, ch := range cfg.chunks {
		base := chunkBase + i*int(cs)
		if len(ch) != int(cs) {
			t.Fatalf("chunk %d has length %d, want chunk_size %d", i, len(ch), cs)
		}
		copy(buf[base:base+int(cs)], ch)
	}
	// ---- slack (hidden blocks / padding) ----
	if len(cfg.slack) > 0 {
		copy(buf[dirEnd:dirEnd+len(cfg.slack)], cfg.slack)
	}
	// ---- Content Section 0 ----
	if len(cfg.content) > 0 {
		copy(buf[contentOff:contentOff+len(cfg.content)], cfg.content)
	}
	return img
}

func buildLzxcControlPayload() []byte {
	b := make([]byte, 32)
	putU32(b, offLzxcCount, 6)
	copy(b[offLzxcMagic:offLzxcMagic+4], magicLZXC)
	putU32(b, offLzxcVersion, 2)
	putU32(b, offLzxcResetInterval, 0x8000)
	putU32(b, offLzxcWindowSize, 0x8000)
	putU32(b, offLzxcCacheSize, 0)
	putU32(b, 0x18, 0)
	putU32(b, 0x1c, 0)
	return b
}

func buildResetTablePayload(uncompressed, compressed, blockLen uint64, offsets []uint64) []byte {
	b := make([]byte, rtHeaderSize+8*len(offsets))
	putU32(b, offRTVersion, rtVersionExpected)
	putU32(b, offRTBlockCount, uint32(len(offsets)))
	putU32(b, offRTEntrySize, rtEntrySizeDefault)
	putU32(b, offRTTableOffset, rtHeaderSize)
	putU64(b, offRTUncompressed, uncompressed)
	putU64(b, offRTCompressed, compressed)
	putU64(b, offRTBlockLen, blockLen)
	for i, off := range offsets {
		putU64(b, rtHeaderSize+8*i, off)
	}
	return b
}

// dirRec is a directory entry specification for the canonical builder.
type dirRec struct {
	name    string
	section uint64
	offset  uint64
	length  uint64
}

// buildValidCHM synthesizes a complete, well-formed ITSF v3 image containing
// an ITSP header, one PMGI root, two chained PMGL leaves, Section 0 files and
// valid LZXC/ResetTable metadata. The inspector must emit zero findings.
func buildValidCHM(t *testing.T) *builtImage {
	t.Helper()
	const cs = uint32(4096)
	const density = uint32(2)

	// Section 1 logical streams (packed contiguously in logical coordinates).
	sec1 := []struct {
		name    string
		payload string
	}{
		{"/topic/faq.html", "<html><body>Frequently asked questions.</body></html>"},
		{"/topic/troubleshoot.html", "<html><body>Troubleshooting gateway scans.</body></html>"},
		{"/topic/welcome.html", "<html><body>Welcome to the CHM inspection fixture.</body></html>"},
	}
	var logicalTotal uint64
	var records []dirRec
	for _, f := range sec1 {
		records = append(records, dirRec{name: f.name, section: 1, offset: logicalTotal, length: uint64(len(f.payload))})
		logicalTotal += uint64(len(f.payload))
	}

	// Section 0 physical streams, packed contiguously from content offset 0.
	sec0 := []struct {
		name    string
		payload []byte
	}{
		{"/index.html", []byte("<!doctype html><html><body>Gateway help index</body></html>\n")},
		{"/help/about.html", []byte("<html><body>About the ITSF static analyzer fixture.</body></html>")},
		{"/help/intro.html", []byte("<html><body>Introduction to CHM structural invariants.</body></html>")},
		{"/assets/style.css", []byte("body{font-family:sans-serif} .ok{color:green}\n")},
		{"/assets/logo.png", []byte{0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0, 'f', 'a', 'k', 'e', '-', 'p', 'n', 'g'}},
	}
	content := []byte{}
	for _, f := range sec0 {
		off := uint64(len(content))
		content = append(content, f.payload...)
		records = append(records, dirRec{name: f.name, section: 0, offset: off, length: uint64(len(f.payload))})
	}

	lzxc := buildLzxcControlPayload()
	lzxcOff := uint64(len(content))
	content = append(content, lzxc...)

	compressedContent := make([]byte, 64)
	for i := range compressedContent {
		compressedContent[i] = byte(i*7 + 1)
	}
	contentOffStream := uint64(len(content))
	content = append(content, compressedContent...)

	rtOffsets := []uint64{0, 12, 24, 40}
	rt := buildResetTablePayload(logicalTotal, uint64(len(compressedContent)), 0x8000, rtOffsets)
	rtOff := uint64(len(content))
	content = append(content, rt...)

	records = append(records,
		dirRec{name: pathControlData, section: 0, offset: lzxcOff, length: uint64(len(lzxc))},
		dirRec{name: pathContent, section: 0, offset: contentOffStream, length: uint64(len(compressedContent))},
		dirRec{name: pathResetTable, section: 0, offset: rtOff, length: uint64(len(rt))},
	)

	// Sort directory records by case-folded name and split into two leaves.
	sortDirRecs(records)
	mid := (len(records) + 1) / 2
	groupA := records[:mid]
	groupB := records[mid:]

	recsA := make([][]byte, 0, len(groupA))
	for _, r := range groupA {
		recsA = append(recsA, pmglRecord(r.name, r.section, r.offset, r.length))
	}
	recsB := make([][]byte, 0, len(groupB))
	for _, r := range groupB {
		recsB = append(recsB, pmglRecord(r.name, r.section, r.offset, r.length))
	}
	pmglA := buildDirectoryChunk(t, magicPMGL, cs, density, -1, 2, recsA)
	pmglB := buildDirectoryChunk(t, magicPMGL, cs, density, 1, -1, recsB)
	pmgiRoot := buildDirectoryChunk(t, magicPMGI, cs, density, -1, -1, [][]byte{
		pmgiRecord(groupA[0].name, 1),
		pmgiRecord(groupB[0].name, 2),
	})

	// Assemble the final image with the PMGI root and two PMGL leaves.
	img := assembleCHM(t, assembleConfig{
		chunkSize: cs, density: density, depth: 2,
		root: 0, first: 1, last: 2,
		chunks:  [][]byte{pmgiRoot, pmglA, pmglB},
		content: content,
	})
	img.streams[pathControlData] = [2]int{int(lzxcOff), len(lzxc)}
	img.streams[pathContent] = [2]int{int(contentOffStream), len(compressedContent)}
	img.streams[pathResetTable] = [2]int{int(rtOff), len(rt)}
	return img
}

func sortDirRecs(recs []dirRec) {
	for i := 1; i < len(recs); i++ {
		for j := i; j > 0 && foldLower(recs[j-1].name) > foldLower(recs[j].name); j-- {
			recs[j-1], recs[j] = recs[j], recs[j-1]
		}
	}
}
