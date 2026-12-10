package zipstream_test

import (
	"archive/zip"
	"bytes"
	"compress/flate"
	"encoding/binary"
	"hash/crc32"
	"io"
	"math/rand"
	"testing"
	"time"

	"formal.local/w11-3a34e05762/zipstream"
)

// refEntry is the expected sequence element taken from the standard
// archive/zip reference implementation.
type refEntry struct {
	Name    string
	Method  uint16
	Content []byte
}

func repeatBytes(s string, n int) []byte {
	return bytes.Repeat([]byte(s), n)
}

func randomBytes(n int, seed int64) []byte {
	r := rand.New(rand.NewSource(seed))
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(r.Intn(256))
	}
	return b
}

// buildReferenceZip produces a real ZIP archive with the standard library
// writer. Its local entries use the streaming convention (front CRC/sizes
// zero, general-purpose bit 3 set, signed 16-byte data descriptors); the
// archive also carries the central directory and EOCD trailer.
func buildReferenceZip(t *testing.T, entries []refEntry, withTime bool) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zip.NewWriter(&buf)
	for _, e := range entries {
		fh := &zip.FileHeader{Name: e.Name, Method: e.Method}
		if withTime {
			fh.Modified = time.Date(2026, time.January, 2, 3, 4, 5, 0, time.UTC)
		}
		w, err := zw.CreateHeader(fh)
		if err != nil {
			t.Fatalf("CreateHeader(%q): %v", e.Name, err)
		}
		if _, err := w.Write(e.Content); err != nil {
			t.Fatalf("write %q: %v", e.Name, err)
		}
	}
	if err := zw.Close(); err != nil {
		t.Fatalf("zip close: %v", err)
	}
	return buf.Bytes()
}

func readReferenceZip(t *testing.T, data []byte) []refEntry {
	t.Helper()
	zr, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
	if err != nil {
		t.Fatalf("zip.NewReader: %v", err)
	}
	out := make([]refEntry, 0, len(zr.File))
	for _, f := range zr.File {
		rc, err := f.Open()
		if err != nil {
			t.Fatalf("open %q: %v", f.Name, err)
		}
		b, err := io.ReadAll(rc)
		_ = rc.Close()
		if err != nil {
			t.Fatalf("read %q: %v", f.Name, err)
		}
		out = append(out, refEntry{Name: f.Name, Method: f.Method, Content: b})
	}
	return out
}

// chunkPlan describes how to split a byte stream into Feed calls.
type chunkPlan struct {
	name string
	size int // fixed chunk size when fixed>0
	max  int // random chunk max (1..max); used when rngSeed>=0
	seed int64
}

func fixedPlan(size int) chunkPlan { return chunkPlan{name: "fixed-" + itoa(size), size: size} }

func randomPlan(seed int64, max int) chunkPlan {
	return chunkPlan{name: "random-seed" + itoa(int(seed)) + "-max" + itoa(max), max: max, seed: seed}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	neg := n < 0
	if neg {
		n = -n
	}
	var b [20]byte
	i := len(b)
	for n > 0 {
		i--
		b[i] = byte('0' + n%10)
		n /= 10
	}
	if neg {
		i--
		b[i] = '-'
	}
	return string(b[i:])
}

// feedChunks feeds data to p according to plan and returns the first error.
func feedChunks(p interface {
	Feed([]byte) error
}, data []byte, plan chunkPlan) error {
	var rng *rand.Rand
	if plan.max > 0 {
		rng = rand.New(rand.NewSource(plan.seed))
	}
	for off := 0; off < len(data); {
		n := plan.size
		if plan.max > 0 {
			n = 1 + rng.Intn(plan.max)
		}
		if n <= 0 {
			n = 1
		}
		if off+n > len(data) {
			n = len(data) - off
		}
		if err := p.Feed(data[off : off+n]); err != nil {
			return err
		}
		off += n
	}
	return nil
}

// ---------- handcrafted sequential stream builder ----------

type byteWriter struct{ b []byte }

func (w *byteWriter) u16(v uint16) {
	var x [2]byte
	binary.LittleEndian.PutUint16(x[:], v)
	w.b = append(w.b, x[:]...)
}

func (w *byteWriter) u32(v uint32) {
	var x [4]byte
	binary.LittleEndian.PutUint32(x[:], v)
	w.b = append(w.b, x[:]...)
}

func (w *byteWriter) u64(v uint64) {
	var x [8]byte
	binary.LittleEndian.PutUint64(x[:], v)
	w.b = append(w.b, x[:]...)
}

func (w *byteWriter) raw(p []byte) { w.b = append(w.b, p...) }

func deflateBytes(t *testing.T, content []byte) []byte {
	t.Helper()
	var out bytes.Buffer
	w, err := flate.NewWriter(&out, flate.DefaultCompression)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := w.Write(content); err != nil {
		t.Fatal(err)
	}
	if err := w.Close(); err != nil {
		t.Fatal(err)
	}
	return out.Bytes()
}

func zip64ExtraField(usize, csize uint64) []byte {
	w := &byteWriter{}
	w.u16(0x0001)
	w.u16(16)
	w.u64(usize)
	w.u64(csize)
	return w.b
}

func extTimeExtraField() []byte {
	w := &byteWriter{}
	w.u16(0x5455) // extended timestamp
	w.u16(5)
	w.raw([]byte{0x01}) // flags: modification time present
	w.u32(1700000000)
	return w.b
}

func unknownExtraField(id uint16, payload []byte) []byte {
	w := &byteWriter{}
	w.u16(id)
	w.u16(uint16(len(payload)))
	w.raw(payload)
	return w.b
}

type descStyle int

const (
	descSigned16 descStyle = iota
	descUnsigned12
	descAbsent
)

type descOverride struct {
	crc   *uint32
	csize *uint32
	usize *uint32
}

// entryParams controls a handcrafted local entry. Zero-value fields mean
// "use the correct streaming convention" unless Front*Mode overrides.
type entryParams struct {
	name         string
	method       uint16
	content      []byte
	flags        uint16 // 0 => 0x0008 when descriptor present semantics default
	extra        []byte
	zip64        bool // set 0xFFFFFFFF markers and append ZIP64 extra with real sizes
	frontCorrect bool // write correct front CRC/sizes (default for front-known tests)
	frontCRC     *uint32
	frontC32     *uint32
	frontU32     *uint32
	desc         descStyle
	descOver     descOverride
}

type entryLayout struct {
	bytes       []byte
	headerOff   int64
	nameOff     int64
	extraOff    int64
	payloadOff  int64
	payloadLen  int
	descOff     int64 // -1 when absent
	descLen     int
	descCRCOff  int64 // -1 when absent
	descCOff    int64
	descUOff    int64
	frontCRCOff int64
	frontCOff   int64
	frontUOff   int64
	crc         uint32
	compLen     int
}

// buildEntry assembles one complete local entry (header + name + extra +
// payload + optional descriptor) and reports field offsets relative to the
// returned byte slice.
func buildEntry(t *testing.T, p entryParams) entryLayout {
	t.Helper()
	content := p.content
	crc := crc32.ChecksumIEEE(content)
	comp := content
	if p.method == zip.Deflate {
		comp = deflateBytes(t, content)
	}
	csize := len(comp)
	usize := len(content)

	flags := p.flags
	if flags == 0 && p.desc != descAbsent {
		flags = 0x0008
	}

	extra := append([]byte(nil), p.extra...)
	if p.zip64 {
		extra = append(extra, zip64ExtraField(uint64(usize), uint64(csize))...)
	}

	var crcField, cField, uField uint32
	switch {
	case p.frontCRC != nil:
		crcField = *p.frontCRC
	case p.frontCorrect:
		crcField = crc
	}
	switch {
	case p.frontC32 != nil:
		cField = *p.frontC32
	case p.zip64:
		cField = uint32(0xFFFFFFFF)
	case p.frontCorrect:
		cField = uint32(csize)
	}
	switch {
	case p.frontU32 != nil:
		uField = *p.frontU32
	case p.zip64:
		uField = uint32(0xFFFFFFFF)
	case p.frontCorrect:
		uField = uint32(usize)
	}

	w := &byteWriter{}
	layout := entryLayout{
		headerOff:   0,
		nameOff:     fileHeaderLenRel,
		frontCRCOff: 14,
		frontCOff:   18,
		frontUOff:   22,
		crc:         crc,
		compLen:     csize,
	}
	w.u32(localSigRel)
	w.u16(20) // version needed
	w.u16(flags)
	w.u16(p.method)
	w.u16(0)    // time
	w.u16(0x21) // date 1980-01-01
	w.u32(crcField)
	w.u32(cField)
	w.u32(uField)
	w.u16(uint16(len(p.name)))
	w.u16(uint16(len(extra)))
	w.raw([]byte(p.name))
	layout.extraOff = int64(30 + len(p.name))
	w.raw(extra)
	layout.payloadOff = int64(len(w.b))
	layout.payloadLen = csize
	w.raw(comp)

	style := p.desc
	if style == descSigned16 || style == descUnsigned12 {
		dcrc, dc, du := crc, uint32(csize), uint32(usize)
		if p.descOver.crc != nil {
			dcrc = *p.descOver.crc
		}
		if p.descOver.csize != nil {
			dc = *p.descOver.csize
		}
		if p.descOver.usize != nil {
			du = *p.descOver.usize
		}
		layout.descOff = int64(len(w.b))
		if style == descSigned16 {
			w.u32(descSigRel)
			layout.descLen = 16
			layout.descCRCOff = layout.descOff + 4
			layout.descCOff = layout.descOff + 8
			layout.descUOff = layout.descOff + 12
		} else {
			layout.descLen = 12
			layout.descCRCOff = layout.descOff
			layout.descCOff = layout.descOff + 4
			layout.descUOff = layout.descOff + 8
		}
		w.u32(dcrc)
		w.u32(dc)
		w.u32(du)
	} else {
		layout.descOff = -1
		layout.descCRCOff = -1
		layout.descCOff = -1
		layout.descUOff = -1
	}
	layout.bytes = w.b
	return layout
}

const (
	localSigRel      uint32 = 0x04034b50
	descSigRel       uint32 = 0x08074b50
	fileHeaderLenRel        = 30
)

// concatEntries concatenates entry byte slices and shifts layouts to the
// absolute offsets within the combined stream.
func concatEntries(parts ...entryLayout) ([]byte, []entryLayout) {
	var out []byte
	layouts := make([]entryLayout, len(parts))
	for i, l := range parts {
		shift := int64(len(out))
		out = append(out, l.bytes...)
		l.headerOff += shift
		l.nameOff += shift
		l.extraOff += shift
		l.payloadOff += shift
		if l.descOff >= 0 {
			l.descOff += shift
			l.descCRCOff += shift
			l.descCOff += shift
			l.descUOff += shift
		}
		l.frontCRCOff += shift
		l.frontCOff += shift
		l.frontUOff += shift
		layouts[i] = l
	}
	return out, layouts
}

func parseWithPlan(t *testing.T, data []byte, plan chunkPlan, opts ...zipstreamOption) (*zipstream.Collector, error) {
	t.Helper()
	c := zipstream.NewCollector()
	p := newParserWithCollector(c, opts...)
	if err := feedChunks(p, data, plan); err != nil {
		return c, err
	}
	if err := p.Finish(); err != nil {
		return c, err
	}
	return c, nil
}
