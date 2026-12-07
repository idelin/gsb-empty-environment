package xarscan

import (
	"bytes"
	"crypto/subtle"
	"encoding/hex"
	"encoding/xml"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"sort"
	"strconv"
	"strings"
)

// heapSegment is one validated heap interval declared by the TOC.
type heapSegment struct {
	owner  string
	role   string // "data", "ea" or "toc-checksum"
	offset uint64 // heap-relative start
	end    uint64 // heap-relative exclusive end
	abs    uint64 // absolute offset in the archive
	length uint64
}

type scanner struct {
	r           io.ReaderAt
	size        uint64
	opts        Options
	rep         *Report
	heapStart   uint64
	segments    []heapSegment
	dataOffsets map[uint64][]string
	pathOwners  map[string]string
	entryCount  int
	entries     []Entry
}

// Scan scans an XAR archive exposed through r with its known size. Only the
// header, the compressed TOC and the heap ranges referenced by the TOC are
// read. Content attacks are returned as critical Findings on the Report; the
// returned error is reserved for usage/I/O failures.
func Scan(r io.ReaderAt, size int64, opts Options) (*Report, error) {
	if r == nil {
		return nil, errors.New("xarscan: Scan requires a non-nil io.ReaderAt")
	}
	if size < 0 {
		return nil, fmt.Errorf("xarscan: negative archive size %d", size)
	}
	opts = opts.withDefaults()
	rep := &Report{Findings: []Finding{}, Entries: []Entry{}}
	sc := &scanner{
		r:           r,
		size:        uint64(size),
		opts:        opts,
		rep:         rep,
		dataOffsets: map[uint64][]string{},
		pathOwners:  map[string]string{},
	}

	if sc.size < HeaderSize {
		sc.addFinding(Finding{
			Code:     CodeTruncatedHeader,
			Severity: SeverityCritical,
			Path:     "<header>",
			Message:  fmt.Sprintf("archive size %d is smaller than the %d-byte XAR header", size, HeaderSize),
		})
		rep.finalize()
		return rep, nil
	}

	rawHeader, err := readRange(r, 0, HeaderSize)
	if err != nil {
		return nil, fmt.Errorf("xarscan: read header: %w", err)
	}
	h := decodeHeader(rawHeader)
	rep.Header = *h

	if h.Magic != HeaderMagic {
		sc.addFinding(Finding{
			Code:     CodeBadMagic,
			Severity: SeverityCritical,
			Path:     "<header>",
			Message:  fmt.Sprintf("magic %q is not the XAR magic %q", h.Magic, HeaderMagic),
		})
		rep.finalize()
		return rep, nil
	}

	if h.Version != HeaderVersion {
		sc.addFinding(Finding{
			Code:     CodeUnsupportedVersion,
			Severity: SeverityCritical,
			Path:     "<header>",
			Message:  fmt.Sprintf("header version %d is unsupported (expected %d)", h.Version, HeaderVersion),
		})
	}

	// The TOC starts at the declared header length; the fixed header is 28
	// bytes. A smaller value overlaps the header fields, so fall back to the
	// fixed size while still recording the anomaly.
	tocStart := uint64(h.HeaderLength)
	switch {
	case h.HeaderLength < HeaderSize:
		sc.addFinding(Finding{
			Code:     CodeBadHeaderLength,
			Severity: SeverityCritical,
			Path:     "<header>",
			Message:  fmt.Sprintf("header length field is %d, smaller than the fixed %d-byte header; using %d for TOC start", h.HeaderLength, HeaderSize, HeaderSize),
		})
		tocStart = HeaderSize
	case h.HeaderLength != HeaderSize:
		sc.addFinding(Finding{
			Code:     CodeBadHeaderLength,
			Severity: SeverityCritical,
			Path:     "<header>",
			Message:  fmt.Sprintf("header length field is %d (expected %d)", h.HeaderLength, HeaderSize),
		})
	}

	tocEnd, ok := checkedAdd(tocStart, h.TOCCompressedSize)
	if !ok || tocEnd > sc.size {
		sc.addFinding(Finding{
			Code:     CodeRangeOutOfBounds,
			Severity: SeverityCritical,
			Path:     "<toc>",
			Message:  fmt.Sprintf("compressed TOC range [%d,%d) (header length %d + compressed length %d) is outside the %d-byte archive or overflows", tocStart, tocEnd, h.HeaderLength, h.TOCCompressedSize, sc.size),
		})
		rep.finalize()
		return rep, nil
	}

	if h.TOCCompressedSize > uint64(opts.MaxTOCCompressedBytes) {
		sc.addFinding(Finding{
			Code:     CodeTOCTooLarge,
			Severity: SeverityCritical,
			Path:     "<toc>",
			Message:  fmt.Sprintf("compressed TOC length %d exceeds configured cap %d", h.TOCCompressedSize, opts.MaxTOCCompressedBytes),
		})
		rep.finalize()
		return rep, nil
	}

	compTOC, err := readRange(r, tocStart, h.TOCCompressedSize)
	if err != nil {
		return nil, fmt.Errorf("xarscan: read compressed TOC: %w", err)
	}

	tocXML, ratio, bomb, derr := decompressTOC(compTOC, opts.MaxTOCUncompressedBytes, opts.MaxCompressionRatio)
	if derr != nil {
		sc.addFinding(Finding{
			Code:     CodeTOCDecompressFailed,
			Severity: SeverityCritical,
			Path:     "<toc>",
			Message:  derr.Error(),
		})
		rep.finalize()
		return rep, nil
	}
	if bomb {
		if ratio > opts.MaxCompressionRatio {
			sc.addFinding(Finding{
				Code:     CodeTOCRatioExceeded,
				Severity: SeverityCritical,
				Path:     "<toc>",
				Message:  fmt.Sprintf("TOC expansion ratio %.1fx exceeds configured maximum %.1fx (%d compressed bytes -> %d expanded)", ratio, opts.MaxCompressionRatio, len(compTOC), len(tocXML)),
			})
		} else {
			sc.addFinding(Finding{
				Code:     CodeTOCBomb,
				Severity: SeverityCritical,
				Path:     "<toc>",
				Message:  fmt.Sprintf("expanded TOC exceeds configured byte cap %d (at least %d bytes produced from %d compressed bytes)", opts.MaxTOCUncompressedBytes, opts.MaxTOCUncompressedBytes, len(compTOC)),
			})
		}
		rep.finalize()
		return rep, nil
	}

	if h.TOCUncompressedSize != uint64(len(tocXML)) {
		sc.addFinding(Finding{
			Code:     CodeTOCSizeMismatch,
			Severity: SeverityWarning,
			Path:     "<toc>",
			Message:  fmt.Sprintf("header declares uncompressed TOC length %d but zlib expanded %d bytes", h.TOCUncompressedSize, len(tocXML)),
		})
	}

	var toc xmlXAR
	if err := xml.Unmarshal(tocXML, &toc); err != nil {
		sc.addFinding(Finding{
			Code:     CodeTOCParseFailed,
			Severity: SeverityCritical,
			Path:     "<toc>",
			Message:  fmt.Sprintf("cannot parse TOC XML: %v", err),
		})
		rep.finalize()
		return rep, nil
	}

	// The heap starts immediately after the compressed TOC.
	sc.heapStart = tocEnd
	rep.HeapStart = int64(tocEnd)
	rep.HeapSize = int64(sc.size - tocEnd)

	tocAlg, tocAlgOK := resolveAlg(toc.TOC.Checksum.Style, h.ChecksumAlg)
	if !tocAlgOK {
		sc.addFinding(Finding{
			Code:     CodeUnknownChecksumAlg,
			Severity: SeverityWarning,
			Path:     "<toc-checksum>",
			Message:  fmt.Sprintf("TOC checksum style %q and header algorithm id %d are not supported", toc.TOC.Checksum.Style, h.ChecksumAlg),
		})
	}
	if !opts.DisableTOCChecksum {
		sc.verifyTOCChecksum(&toc.TOC, compTOC, tocAlg, tocAlgOK)
	}

	sc.walk(toc.TOC.Files, nil, "")
	sc.analyzeAliasesAndOverlaps()

	rep.EntryCount = sc.entryCount
	rep.Entries = sc.entries
	rep.finalize()
	return rep, nil
}

// ScanBytes scans an in-memory XAR archive.
func ScanBytes(data []byte, opts Options) (*Report, error) {
	return Scan(bytes.NewReader(data), int64(len(data)), opts)
}

// ScanFile scans the XAR archive at path. The file is opened read-only and
// only ranges required by the scan are read.
func ScanFile(path string, opts Options) (*Report, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, fmt.Errorf("xarscan: open %q: %w", path, err)
	}
	defer f.Close()
	info, err := f.Stat()
	if err != nil {
		return nil, fmt.Errorf("xarscan: stat %q: %w", path, err)
	}
	return Scan(f, info.Size(), opts)
}

// Check scans data with DefaultOptions; it is the shortest entry point for
// gateways that do not need custom limits.
func Check(data []byte) (*Report, error) {
	return ScanBytes(data, DefaultOptions())
}

func (r *Report) finalize() {
	r.Safe = true
	for i := range r.Findings {
		if r.Findings[i].Severity == SeverityCritical {
			r.Safe = false
			return
		}
	}
}

func (sc *scanner) addFinding(f Finding) {
	if len(sc.rep.Findings) >= sc.opts.MaxFindings {
		return
	}
	sc.rep.Findings = append(sc.rep.Findings, f)
}

// checkedAdd returns a+b and false on uint64 overflow.
func checkedAdd(a, b uint64) (uint64, bool) {
	if a > math.MaxUint64-b {
		return 0, false
	}
	return a + b, true
}

// readRange reads exactly length bytes at off from r.
func readRange(r io.ReaderAt, off, length uint64) ([]byte, error) {
	if length == 0 {
		return []byte{}, nil
	}
	end, ok := checkedAdd(off, length)
	if !ok || end > math.MaxInt64 {
		return nil, fmt.Errorf("range [%d,%d) is outside addressable memory", off, length)
	}
	buf := make([]byte, int(length))
	rr := io.NewSectionReader(r, int64(off), int64(length))
	if _, err := io.ReadFull(rr, buf); err != nil {
		return nil, err
	}
	return buf, nil
}

func (sc *scanner) parseU64(raw, path, field string) (uint64, bool) {
	s := strings.TrimSpace(raw)
	if s == "" {
		sc.addFinding(Finding{
			Code:     CodeNumericInvalid,
			Severity: SeverityCritical,
			Path:     path,
			Message:  fmt.Sprintf("missing <%s> declaration", field),
		})
		return 0, false
	}
	v, err := strconv.ParseUint(s, 10, 64)
	if err != nil {
		sc.addFinding(Finding{
			Code:     CodeNumericInvalid,
			Severity: SeverityCritical,
			Path:     path,
			Message:  fmt.Sprintf("invalid %s value %q: %v", field, s, err),
		})
		return 0, false
	}
	return v, true
}

// preferHeapChecksum returns the checksum declaration covering the bytes stored
// in the heap: Apple's "archived-checksum" wins, then the classic "checksum".
func preferHeapChecksum(classic, archived *xmlChecksum) *xmlChecksum {
	if archived != nil {
		return archived
	}
	return classic
}

func (sc *scanner) verifyTOCChecksum(toc *xmlTOC, comp []byte, alg digestAlg, algOK bool) {
	c := toc.Checksum
	inline := strings.TrimSpace(c.Text)
	refOffset := strings.TrimSpace(c.Offset)
	refSize := strings.TrimSpace(c.Size)
	hasRef := refOffset != "" || refSize != ""

	if !hasRef && inline == "" {
		sc.addFinding(Finding{
			Code:     CodeTOCChecksumMissing,
			Severity: SeverityCritical,
			Path:     "<toc-checksum>",
			Message:  "TOC <checksum> element is empty; the TOC integrity anchor is absent",
		})
		return
	}
	if !algOK {
		return // unknown-algorithm finding already recorded by Scan
	}
	expected := digestRaw(alg, comp)

	if hasRef {
		off, okOff := sc.parseU64(refOffset, "<toc-checksum>", "checksum offset")
		size, okSize := sc.parseU64(refSize, "<toc-checksum>", "checksum size")
		if !okOff || !okSize {
			sc.addFinding(Finding{
				Code:     CodeTOCChecksumMalformed,
				Severity: SeverityCritical,
				Path:     "<toc-checksum>",
				Message:  "TOC checksum reference must declare numeric <offset> and <size>",
			})
			return
		}
		abs, ok := checkedAdd(sc.heapStart, off)
		if !ok {
			sc.addFinding(Finding{
				Code:     CodeRangeOverflow,
				Severity: SeverityCritical,
				Path:     "<toc-checksum>",
				Message:  fmt.Sprintf("TOC checksum offset %d overflows when added to heap start %d", off, sc.heapStart),
			})
			return
		}
		end, ok := checkedAdd(abs, size)
		if !ok || end > sc.size {
			sc.addFinding(Finding{
				Code:     CodeRangeOutOfBounds,
				Severity: SeverityCritical,
				Path:     "<toc-checksum>",
				Message:  fmt.Sprintf("TOC checksum range [%d,%d) is outside the %d-byte archive", abs, end, sc.size),
			})
			return
		}
		sc.segments = append(sc.segments, heapSegment{
			owner: "<toc-checksum>", role: "toc-checksum",
			offset: off, end: end - sc.heapStart, abs: abs, length: size,
		})
		stored, err := readRange(sc.r, abs, size)
		if err != nil {
			sc.addFinding(Finding{
				Code:     CodeRangeOutOfBounds,
				Severity: SeverityCritical,
				Path:     "<toc-checksum>",
				Message:  fmt.Sprintf("cannot read TOC checksum bytes: %v", err),
			})
			return
		}
		if size != uint64(alg.size) || subtle.ConstantTimeCompare(stored, expected) != 1 {
			sc.addFinding(Finding{
				Code:     CodeTOCChecksumMismatch,
				Severity: SeverityCritical,
				Path:     "<toc-checksum>",
				Message:  fmt.Sprintf("TOC %s digest at heap offset %d (declared size %d) does not match the digest of the %d compressed TOC bytes (expected %s)", alg.style, off, size, len(comp), hex.EncodeToString(expected)),
			})
		}
		return
	}

	rawDecl, err := hex.DecodeString(inline)
	if err != nil || len(rawDecl) != alg.size {
		sc.addFinding(Finding{
			Code:     CodeTOCChecksumMalformed,
			Severity: SeverityCritical,
			Path:     "<toc-checksum>",
			Message:  fmt.Sprintf("inline TOC %s checksum %q is not a valid %d-byte hex digest", alg.style, inline, alg.size),
		})
		return
	}
	if subtle.ConstantTimeCompare(rawDecl, expected) != 1 {
		sc.addFinding(Finding{
			Code:     CodeTOCChecksumMismatch,
			Severity: SeverityCritical,
			Path:     "<toc-checksum>",
			Message:  fmt.Sprintf("inline TOC %s checksum does not match the digest of the compressed TOC (expected %s)", alg.style, hex.EncodeToString(expected)),
		})
	}
}

func (sc *scanner) walk(nodes []*xmlFile, ancestors []string, parentPath string) {
	for _, node := range nodes {
		if node == nil {
			continue
		}
		if sc.entryCount >= sc.opts.MaxEntries {
			sc.addFinding(Finding{
				Code:     CodeTooManyEntries,
				Severity: SeverityCritical,
				Path:     parentPath,
				Message:  fmt.Sprintf("entry count exceeds configured maximum %d; traversal stopped", sc.opts.MaxEntries),
			})
			return
		}
		sc.entryCount++

		logical := joinLogicalPath(ancestors, node.Name)
		names := make([]string, 0, len(ancestors)+1)
		names = append(names, ancestors...)
		names = append(names, node.Name)

		for _, name := range names {
			hasNUL, absolute, traversal := inspectName(name)
			switch {
			case hasNUL:
				sc.addFinding(Finding{Code: CodePathNUL, Severity: SeverityCritical, Path: logical, Message: fmt.Sprintf("path component %q contains a NUL byte", name)})
			case absolute:
				sc.addFinding(Finding{Code: CodePathAbsolute, Severity: SeverityCritical, Path: logical, Message: fmt.Sprintf("path component %q is an absolute path", name)})
			case traversal:
				sc.addFinding(Finding{Code: CodePathTraversal, Severity: SeverityCritical, Path: logical, Message: fmt.Sprintf("path component %q contains a \"..\" traversal segment", name)})
			}
		}

		if first, exists := sc.pathOwners[logical]; exists {
			sc.addFinding(Finding{
				Code:     CodeDuplicatePath,
				Severity: SeverityCritical,
				Path:     logical,
				NodeID:   node.ID,
				Message:  fmt.Sprintf("logical path %q is declared more than once (first node id %q); later entry would overwrite the earlier one", logical, first),
			})
		} else {
			sc.pathOwners[logical] = node.ID
		}

		if node.Link != nil {
			cleaned, escapes, absolute := resolveLinkTarget(parentPath, node.Link.Path)
			if escapes {
				reason := "resolves above the archive root"
				if absolute {
					reason = "is an absolute path"
				}
				sc.addFinding(Finding{
					Code:     CodeSymlinkEscape,
					Severity: SeverityCritical,
					Path:     logical,
					NodeID:   node.ID,
					Message:  fmt.Sprintf("symlink target %q %s (resolved %q); extraction could write outside the archive", strings.TrimSpace(node.Link.Path), reason, cleaned),
				})
			}
		}

		entry := Entry{Path: logical, Name: node.Name, Type: node.Type, NodeID: node.ID}
		if node.Link != nil {
			entry.LinkTarget = node.Link.Path
		}
		if node.Data != nil {
			inspected := sc.inspectSegment(logical, node.ID, "data",
				node.Data.Offset, node.Data.Length, node.Data.Size,
				preferHeapChecksum(node.Data.Checksum, node.Data.ArchivedChecksum))
			entry.Data = &inspected.Segment
		}
		entry.EACount = len(node.EAs)
		for _, ea := range node.EAs {
			eaPath := logical + "#ea:" + ea.Name
			sc.inspectSegment(eaPath, node.ID, "ea", ea.Offset, ea.Length, ea.Size,
				preferHeapChecksum(ea.Checksum, ea.ArchivedChecksum))
		}
		sc.entries = append(sc.entries, entry)

		sc.walk(node.Children, names, logical)
	}
}

type segmentInspection struct {
	Segment Segment
	heap    heapSegment
}

func (sc *scanner) inspectSegment(owner, nodeID, role, offsetRaw, lengthRaw, sizeRaw string, decl *xmlChecksum) segmentInspection {
	result := segmentInspection{Segment: Segment{}}
	off, okOff := sc.parseU64(offsetRaw, owner, "offset")
	length, okLength := sc.parseU64(lengthRaw, owner, "length")
	size, okSize := sc.parseU64(sizeRaw, owner, "size")
	result.Segment.Offset = off
	result.Segment.Length = length
	result.Segment.Size = size
	if decl != nil {
		result.Segment.Checksum = strings.TrimSpace(decl.Value)
		result.Segment.ChecksumAlg = strings.ToLower(strings.TrimSpace(decl.Style))
	}
	if !okOff || !okLength || !okSize {
		return result
	}

	absStart, ok := checkedAdd(sc.heapStart, off)
	if !ok {
		sc.addFinding(Finding{
			Code:     CodeRangeOverflow,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("%s offset %d overflows uint64 when added to heap start %d", role, off, sc.heapStart),
		})
		return result
	}
	absEnd, ok := checkedAdd(absStart, length)
	if !ok {
		sc.addFinding(Finding{
			Code:     CodeRangeOverflow,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("%s range offset %d + length %d overflows uint64", role, off, length),
		})
		return result
	}
	if absEnd > sc.size {
		sc.addFinding(Finding{
			Code:     CodeRangeOutOfBounds,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("%s heap range absolute [%d,%d) (heap-relative offset %d length %d) exceeds archive size %d", role, absStart, absEnd, off, length, sc.size),
		})
		return result
	}

	result.Segment.InBounds = true
	seg := heapSegment{
		owner: owner, role: role,
		offset: off, end: absEnd - sc.heapStart, abs: absStart, length: length,
	}
	result.heap = seg
	sc.segments = append(sc.segments, seg)
	if role == "data" && length > 0 {
		sc.dataOffsets[off] = append(sc.dataOffsets[off], owner)
	}
	if decl != nil && !sc.opts.DisableContentHashes {
		sc.verifyHeapChecksum(owner, nodeID, seg, decl)
	}
	return result
}

func (sc *scanner) verifyHeapChecksum(owner, nodeID string, seg heapSegment, decl *xmlChecksum) {
	alg, ok := resolveAlg(decl.Style, sc.rep.Header.ChecksumAlg)
	if !ok {
		sc.addFinding(Finding{
			Code:     CodeUnknownChecksumAlg,
			Severity: SeverityWarning,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("unsupported checksum style %q and header algorithm id %d; heap hash not verified", decl.Style, sc.rep.Header.ChecksumAlg),
		})
		return
	}
	declHex := strings.TrimSpace(decl.Value)
	rawDecl, err := hex.DecodeString(declHex)
	if err != nil || len(rawDecl) != alg.size {
		sc.addFinding(Finding{
			Code:     CodeChecksumMalformed,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("declared %s checksum %q is not a valid %d-byte hex digest", alg.style, declHex, alg.size),
		})
		return
	}
	hasher := alg.newHash()
	if _, err := io.Copy(hasher, io.NewSectionReader(sc.r, int64(seg.abs), int64(seg.length))); err != nil {
		sc.addFinding(Finding{
			Code:     CodeRangeOutOfBounds,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("cannot hash heap range [%d,%d): %v", seg.abs, seg.abs+seg.length, err),
		})
		return
	}
	actual := hasher.Sum(nil)
	if subtle.ConstantTimeCompare(rawDecl, actual) != 1 {
		sc.addFinding(Finding{
			Code:     CodeChecksumMismatch,
			Severity: SeverityCritical,
			Path:     owner,
			NodeID:   nodeID,
			Message:  fmt.Sprintf("heap bytes at offset %d length %d have %s digest %s but TOC declares %s", seg.offset, seg.length, alg.style, hex.EncodeToString(actual), declHex),
		})
	}
}

// analyzeAliasesAndOverlaps performs the cross-entry heap interval checks.
func (sc *scanner) analyzeAliasesAndOverlaps() {
	offsets := make([]uint64, 0, len(sc.dataOffsets))
	for off := range sc.dataOffsets {
		offsets = append(offsets, off)
	}
	sort.Slice(offsets, func(i, j int) bool { return offsets[i] < offsets[j] })
	for _, off := range offsets {
		owners := sc.dataOffsets[off]
		if len(owners) > 1 {
			sc.addFinding(Finding{
				Code:     CodeHeapAlias,
				Severity: SeverityCritical,
				Path:     strings.Join(owners, " | "),
				Message:  fmt.Sprintf("%d data entries alias the same heap offset %d: %s", len(owners), off, strings.Join(owners, " | ")),
			})
		}
	}

	segs := make([]heapSegment, len(sc.segments))
	copy(segs, sc.segments)
	sort.SliceStable(segs, func(i, j int) bool {
		if segs[i].offset != segs[j].offset {
			return segs[i].offset < segs[j].offset
		}
		return segs[i].end > segs[j].end
	})

	for i := 0; i < len(segs); i++ {
		for j := i + 1; j < len(segs); j++ {
			if segs[j].offset >= segs[i].end {
				break
			}
			// Identical-offset data pairs are reported specifically as aliases.
			if segs[i].role == "data" && segs[j].role == "data" && segs[i].offset == segs[j].offset {
				continue
			}
			sc.addFinding(Finding{
				Code:     CodeHeapOverlap,
				Severity: SeverityCritical,
				Path:     segs[i].owner + " <> " + segs[j].owner,
				Message:  fmt.Sprintf("heap intervals overlap: %s [%d,%d) vs %s [%d,%d)", segs[i].owner, segs[i].offset, segs[i].end, segs[j].owner, segs[j].offset, segs[j].end),
			})
		}
	}
}
