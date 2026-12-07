package xarscan_test

import (
	"bytes"
	"compress/zlib"
	"crypto/md5"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"hash"
	"strings"
	"testing"

	"formal.local/w08-a277a6c99e/xarscan"
)

// testDigestHex computes a lowercase hex digest with a test-local algorithm
// map (the scanner's algorithm table is internal).
func testDigestHex(style string, b []byte) string {
	return hex.EncodeToString(testDigestRaw(style, b))
}

func testDigestRaw(style string, b []byte) []byte {
	var h hash.Hash
	switch strings.ToLower(style) {
	case "md5":
		h = md5.New()
	case "sha256":
		h = sha256.New()
	case "sha512":
		h = sha512.New()
	default:
		h = sha1.New()
	}
	_, _ = h.Write(b)
	return h.Sum(nil)
}

func testDigestLen(style string) int {
	switch strings.ToLower(style) {
	case "md5":
		return md5.Size
	case "sha256":
		return sha256.Size
	case "sha512":
		return sha512.Size
	default:
		return sha1.Size
	}
}

func styleFromHeaderAlg(alg uint32) string {
	switch alg {
	case xarscan.AlgMD5:
		return "md5"
	case xarscan.AlgSHA256:
		return "sha256"
	case xarscan.AlgSHA512:
		return "sha512"
	default:
		return "sha1"
	}
}

func zlibCompress(t *testing.T, raw []byte) []byte {
	t.Helper()
	var buf bytes.Buffer
	zw := zlib.NewWriter(&buf)
	if _, err := zw.Write(raw); err != nil {
		t.Fatalf("zlib write: %v", err)
	}
	if err := zw.Close(); err != nil {
		t.Fatalf("zlib close: %v", err)
	}
	return buf.Bytes()
}

func xmlEscape(s string) string {
	return strings.NewReplacer("&", "&amp;", "<", "&lt;", ">", "&gt;", `"`, "&quot;").Replace(s)
}

// tbNode is one declarative TOC tree node.
type tbNode struct {
	Name     string
	Type     string
	Link     string
	LinkType string
	Content  []byte

	// ChecksumStyle selects the <checksum style> for the data block.
	ChecksumStyle string
	// DeclChecksum: "" auto-compute over Content; "omit" removes the element;
	// any other value is emitted verbatim as the declared hex digest.
	DeclChecksum string

	// Force* override the heap placement/size declarations (attack samples).
	ForceOffset *uint64
	ForceLength *uint64
	ForceSize   *uint64

	Children []*tbNode

	assignedOff   uint64
	assignedLen   uint64
	assignedCksum string
}

func (n *tbNode) dataOffset() uint64 {
	if n.ForceOffset != nil {
		return *n.ForceOffset
	}
	return n.assignedOff
}

func (n *tbNode) dataLength() uint64 {
	if n.ForceLength != nil {
		return *n.ForceLength
	}
	return n.assignedLen
}

func (n *tbNode) dataSize() uint64 {
	if n.ForceSize != nil {
		return *n.ForceSize
	}
	return n.dataLength()
}

// tbConfig controls archive-level construction.
type tbConfig struct {
	HeaderAlg    uint32
	HeaderLength uint16
	Version      uint16
	TOCAlgStyle  string

	// TOCChecksumMode: "ref" (canonical heap-reference, default),
	// "inline" (explicit TOCInlineHex), "omit" (no checksum element).
	TOCChecksumMode string
	TOCInlineHex    string
	// BadTOCDigest stores an incorrect raw TOC digest in the heap.
	BadTOCDigest bool
	// TOCUncompDecl overrides the header's uncompressed TOC length.
	TOCUncompDecl *uint64
	// TOCXML replaces generated XML entirely (bomb / malformed samples).
	TOCXML []byte
	// HeapExtra appends raw bytes to the heap after the reserved digest.
	HeapExtra []byte
}

func defaultTBConfig() tbConfig {
	return tbConfig{
		HeaderAlg:       xarscan.AlgSHA1,
		HeaderLength:    xarscan.HeaderSize,
		Version:         xarscan.HeaderVersion,
		TOCChecksumMode: "ref",
	}
}

// tbBuilder assembles deterministic XAR archives with correct offsets and
// digests by default; attack knobs on nodes/config produce malicious variants.
type tbBuilder struct {
	t     *testing.T
	cfg   tbConfig
	heap  []byte
	nodes []*tbNode
	idSeq int
}

func newBuilder(t *testing.T, cfg ...tbConfig) *tbBuilder {
	t.Helper()
	c := defaultTBConfig()
	if len(cfg) > 0 {
		c = cfg[0]
		if c.HeaderAlg == 0 && c.TOCAlgStyle == "" {
			c.HeaderAlg = xarscan.AlgSHA1
		}
		if c.HeaderLength == 0 {
			c.HeaderLength = xarscan.HeaderSize
		}
		if c.Version == 0 {
			c.Version = xarscan.HeaderVersion
		}
		if c.TOCChecksumMode == "" {
			c.TOCChecksumMode = "ref"
		}
	}
	style := c.TOCAlgStyle
	if style == "" {
		style = styleFromHeaderAlg(c.HeaderAlg)
	}
	c.TOCAlgStyle = style
	b := &tbBuilder{t: t, cfg: c}
	if c.TOCChecksumMode == "ref" {
		// Canonical layout: raw TOC digest occupies heap offset 0.
		b.heap = make([]byte, testDigestLen(style))
	}
	return b
}

func (b *tbBuilder) add(n *tbNode) *tbNode {
	b.nodes = append(b.nodes, n)
	return n
}

// file creates a file node. Register it with add for a top-level entry or
// pass it as a child of a directory node.
func (b *tbBuilder) file(name string, content []byte) *tbNode {
	return &tbNode{Name: name, Type: "file", Content: content}
}

func (b *tbBuilder) dir(name string, children ...*tbNode) *tbNode {
	return &tbNode{Name: name, Type: "directory", Children: children}
}

func (b *tbBuilder) symlink(name, target string) *tbNode {
	return &tbNode{Name: name, Type: "symlink", Link: target, LinkType: "file"}
}

func ptrU64(v uint64) *uint64 { return &v }

// layout assigns heap offsets and auto-computes data checksums.
func (b *tbBuilder) layout(nodes []*tbNode) {
	for _, n := range nodes {
		style := n.ChecksumStyle
		if style == "" {
			style = b.cfg.TOCAlgStyle
		}
		if n.Content != nil && n.ForceOffset == nil {
			n.assignedOff = uint64(len(b.heap))
			b.heap = append(b.heap, n.Content...)
			n.assignedLen = uint64(len(n.Content))
		}
		if n.Content != nil && n.DeclChecksum == "" {
			n.assignedCksum = testDigestHex(style, n.Content)
		}
		b.layout(n.Children)
	}
}

func (b *tbBuilder) nextID() int {
	b.idSeq++
	return b.idSeq
}

func (b *tbBuilder) writeNode(sb *strings.Builder, n *tbNode) {
	id := b.nextID()
	fmt.Fprintf(sb, `<file id="%d">`, id)
	fmt.Fprintf(sb, `<name>%s</name>`, xmlEscape(n.Name))
	if n.Type != "" {
		fmt.Fprintf(sb, `<type>%s</type>`, xmlEscape(n.Type))
	}
	if n.Link != "" {
		linkType := n.LinkType
		if linkType == "" {
			linkType = "file"
		}
		fmt.Fprintf(sb, `<link type=%q>%s</link>`, xmlEscape(linkType), xmlEscape(n.Link))
	}
	if n.Content != nil || n.ForceOffset != nil {
		style := n.ChecksumStyle
		if style == "" {
			style = b.cfg.TOCAlgStyle
		}
		cksumXML := ""
		switch n.DeclChecksum {
		case "omit":
		case "":
			if n.assignedCksum != "" {
				cksumXML = fmt.Sprintf(`<checksum style=%q>%s</checksum>`, style, n.assignedCksum)
			}
		default:
			cksumXML = fmt.Sprintf(`<checksum style=%q>%s</checksum>`, style, n.DeclChecksum)
		}
		fmt.Fprintf(sb, `<data><offset>%d</offset><length>%d</length><size>%d</size>%s</data>`,
			n.dataOffset(), n.dataLength(), n.dataSize(), cksumXML)
	}
	for _, child := range n.Children {
		b.writeNode(sb, child)
	}
	sb.WriteString(`</file>`)
}

// Build renders the TOC XML, compresses it, anchors the TOC digest and
// returns the complete archive bytes.
func (b *tbBuilder) Build() []byte {
	b.layout(b.nodes)
	if len(b.cfg.HeapExtra) > 0 {
		b.heap = append(b.heap, b.cfg.HeapExtra...)
	}

	var tocXML []byte
	if len(b.cfg.TOCXML) > 0 {
		tocXML = b.cfg.TOCXML
	} else {
		var sb strings.Builder
		sb.WriteString(`<?xml version="1.0" encoding="UTF-8"?>`)
		sb.WriteString(`<xar><toc>`)
		switch b.cfg.TOCChecksumMode {
		case "ref":
			fmt.Fprintf(&sb, `<checksum style=%q><size>%d</size><offset>0</offset></checksum>`,
				b.cfg.TOCAlgStyle, testDigestLen(b.cfg.TOCAlgStyle))
		case "inline":
			if b.cfg.TOCInlineHex == "" {
				b.cfg.TOCInlineHex = strings.Repeat("0", testDigestLen(b.cfg.TOCAlgStyle)*2)
			}
			fmt.Fprintf(&sb, `<checksum style=%q>%s</checksum>`, b.cfg.TOCAlgStyle, b.cfg.TOCInlineHex)
		case "omit":
			// no checksum element
		default:
			b.t.Fatalf("unknown TOCChecksumMode %q", b.cfg.TOCChecksumMode)
		}
		for _, n := range b.nodes {
			b.writeNode(&sb, n)
		}
		sb.WriteString(`</toc></xar>`)
		tocXML = []byte(sb.String())
	}

	comp := zlibCompress(b.t, tocXML)

	heap := b.heap
	if b.cfg.TOCChecksumMode == "ref" && len(heap) >= testDigestLen(b.cfg.TOCAlgStyle) {
		digestLen := testDigestLen(b.cfg.TOCAlgStyle)
		if b.cfg.BadTOCDigest {
			for i := 0; i < digestLen; i++ {
				heap[i] = 0xBB
			}
		} else {
			copy(heap[:digestLen], testDigestRaw(b.cfg.TOCAlgStyle, comp))
		}
	}

	var header [xarscan.HeaderSize]byte
	copy(header[0:4], xarscan.HeaderMagic)
	binary.BigEndian.PutUint16(header[4:6], b.cfg.HeaderLength)
	binary.BigEndian.PutUint16(header[6:8], b.cfg.Version)
	binary.BigEndian.PutUint64(header[8:16], uint64(len(comp)))
	uncomp := uint64(len(tocXML))
	if b.cfg.TOCUncompDecl != nil {
		uncomp = *b.cfg.TOCUncompDecl
	}
	binary.BigEndian.PutUint64(header[16:24], uncomp)
	binary.BigEndian.PutUint32(header[24:28], b.cfg.HeaderAlg)

	arc := make([]byte, 0, len(header)+len(comp)+len(heap))
	arc = append(arc, header[:]...)
	arc = append(arc, comp...)
	arc = append(arc, heap...)
	return arc
}

// heapStartOf returns the absolute offset of the heap in a built archive.
func heapStartOf(arc []byte) uint64 {
	headerLen := uint64(binary.BigEndian.Uint16(arc[4:6]))
	compLen := binary.BigEndian.Uint64(arc[8:16])
	return headerLen + compLen
}

// assembleArchive builds an archive from raw TOC XML and heap with full header
// control; used by bomb and header-edge tests.
func assembleArchive(t *testing.T, alg uint32, headerLength uint16, version uint16, tocXML, heap []byte, compLenOverride, uncompLenOverride *uint64) []byte {
	t.Helper()
	comp := zlibCompress(t, tocXML)
	var header [xarscan.HeaderSize]byte
	copy(header[0:4], xarscan.HeaderMagic)
	if headerLength == 0 {
		headerLength = xarscan.HeaderSize
	}
	if version == 0 {
		version = xarscan.HeaderVersion
	}
	binary.BigEndian.PutUint16(header[4:6], headerLength)
	binary.BigEndian.PutUint16(header[6:8], version)
	cl := uint64(len(comp))
	if compLenOverride != nil {
		cl = *compLenOverride
	}
	ul := uint64(len(tocXML))
	if uncompLenOverride != nil {
		ul = *uncompLenOverride
	}
	binary.BigEndian.PutUint64(header[8:16], cl)
	binary.BigEndian.PutUint64(header[16:24], ul)
	binary.BigEndian.PutUint32(header[24:28], alg)
	arc := make([]byte, 0, len(header)+len(comp)+len(heap))
	arc = append(arc, header[:]...)
	arc = append(arc, comp...)
	arc = append(arc, heap...)
	return arc
}

func scanMust(t *testing.T, arc []byte, opts xarscan.Options) *xarscan.Report {
	t.Helper()
	rep, err := xarscan.ScanBytes(arc, opts)
	if err != nil {
		t.Fatalf("ScanBytes returned error: %v", err)
	}
	if rep == nil {
		t.Fatal("ScanBytes returned nil report")
	}
	return rep
}

func dumpFindings(rep *xarscan.Report) string {
	var sb strings.Builder
	for _, f := range rep.Findings {
		fmt.Fprintf(&sb, "  - [%s] %s path=%q: %s\n", f.Severity, f.Code, f.Path, f.Message)
	}
	if len(rep.Findings) == 0 {
		sb.WriteString("  (no findings)\n")
	}
	return sb.String()
}

func requireCode(t *testing.T, rep *xarscan.Report, code string) xarscan.Finding {
	t.Helper()
	for _, f := range rep.Findings {
		if f.Code == code {
			return f
		}
	}
	t.Fatalf("expected finding code %s but report had:\n%s", code, dumpFindings(rep))
	return xarscan.Finding{}
}

func requireNoCode(t *testing.T, rep *xarscan.Report, code string) {
	t.Helper()
	if rep.HasCode(code) {
		t.Fatalf("did not expect finding %s but got:\n%s", code, dumpFindings(rep))
	}
}

func requireSafe(t *testing.T, rep *xarscan.Report) {
	t.Helper()
	if !rep.Safe {
		t.Fatalf("expected safe report but got critical findings:\n%s", dumpFindings(rep))
	}
}

func requireUnsafe(t *testing.T, rep *xarscan.Report) {
	t.Helper()
	if rep.Safe {
		t.Fatalf("expected unsafe report but scan produced no critical findings:\n%s", dumpFindings(rep))
	}
}

// repetitiveTOC builds a highly compressible XML TOC of roughly the given
// number of repeated file nodes.
func repetitiveTOC(repeats int) []byte {
	var sb strings.Builder
	sb.WriteString(`<?xml version="1.0" encoding="UTF-8"?><xar><toc>`)
	unit := `<file><name>aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa</name><type>file</type></file>`
	for i := 0; i < repeats; i++ {
		sb.WriteString(unit)
	}
	sb.WriteString(`</toc></xar>`)
	return []byte(sb.String())
}
