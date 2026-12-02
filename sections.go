package chm

import (
	"sort"
	"strings"
)

type byteInterval struct {
	path  string
	chunk int
	start uint64
	end   uint64
}

func (s *scanner) streamBytes(f *ChmFile) ([]byte, int64, bool) {
	n := uint64(len(s.data))
	base := uint64(s.hdr.ContentOffset)
	start, ok := checkedAddU64(base, f.Offset)
	if !ok || start > n || f.Length > n-start {
		return nil, 0, false
	}
	end := start + f.Length
	return s.data[start:end], int64(start), true
}

// auditSections builds physical (Section 0) and logical (Section 1) byte
// interval tables, detects overlapping mappings (double-view tampering),
// out-of-bounds ranges and unreferenced isolated byte gaps.
func (s *scanner) auditSections() {
	n := uint64(len(s.data))
	contentBase := uint64(s.hdr.ContentOffset)

	var sec0, sec1 []byteInterval
	counts := map[uint32]int{}

	for i := range s.files {
		f := &s.files[i]
		counts[f.Section]++
		switch f.Section {
		case 0:
			if f.Length == 0 {
				continue
			}
			start, ok := checkedAddU64(contentBase, f.Offset)
			if !ok || start > n || f.Length > n-start {
				s.add(CodeFileRangeOutOfBounds, SeverityCritical, off64(minU64(contentBase, n)), f.Name, f.Chunk,
					map[string]any{"section": 0, "offset": f.Offset, "length": f.Length, "content_offset": contentBase, "file_size": n},
					"Section 0 file %q maps to [%d,+%d) relative to content offset %d, outside file size %d",
					f.Name, f.Offset, f.Length, contentBase, n)
				continue
			}
			sec0 = append(sec0, byteInterval{path: f.Name, chunk: f.Chunk, start: start, end: start + f.Length})
		case 1:
			if f.Length == 0 {
				continue
			}
			end, ok := checkedAddU64(f.Offset, f.Length)
			if !ok {
				s.add(CodeSection1LogicalBounds, SeverityCritical, 0, f.Name, f.Chunk,
					map[string]any{"offset": f.Offset, "length": f.Length},
					"Section 1 file %q logical range offset+length overflows uint64", f.Name)
				continue
			}
			if end > s.section1LogicalEnd {
				s.section1LogicalEnd = end
			}
			sec1 = append(sec1, byteInterval{path: f.Name, chunk: f.Chunk, start: f.Offset, end: end})
		default:
			s.add(CodeContentSectionInvalid, SeverityHigh, 0, f.Name, f.Chunk,
				map[string]any{"section": f.Section},
				"directory entry %q references unsupported content section %d (only 0 and 1 are defined)",
				f.Name, f.Section)
		}
	}

	overlaps0 := s.detectIntervalOverlaps(sec0, 0)
	overlaps1 := s.detectIntervalOverlaps(sec1, 1)
	s.scanUnreferencedGaps(sec0, contentBase, n, 0)
	s.scanUnreferencedGaps(sec1, 0, s.section1LogicalEnd, 1)

	s.rep.Sections = append(s.rep.Sections,
		ChmSectionInfo{
			Number:       0,
			BaseOffset:   off64(contentBase),
			Entries:      int(counts[0]),
			OverlapPairs: overlaps0,
		},
		ChmSectionInfo{
			Number:       1,
			BaseOffset:   0,
			Entries:      int(counts[1]),
			OverlapPairs: overlaps1,
			LogicalEnd:   s.section1LogicalEnd,
		},
	)
}

// detectIntervalOverlaps sweeps sorted intervals and reports every mapping
// that overlaps an earlier mapping. The running maximum-end owner is used so
// the sweep is O(n log n) while still exposing each double-view collision.
func (s *scanner) detectIntervalOverlaps(ivs []byteInterval, section int) int {
	if len(ivs) < 2 {
		return 0
	}
	sorted := make([]byteInterval, len(ivs))
	copy(sorted, ivs)
	sort.SliceStable(sorted, func(i, j int) bool {
		if sorted[i].start != sorted[j].start {
			return sorted[i].start < sorted[j].start
		}
		return sorted[i].end > sorted[j].end
	})

	pairs := 0
	var maxOwner byteInterval
	haveOwner := false
	var maxEnd uint64
	for _, iv := range sorted {
		if haveOwner && iv.start < maxEnd {
			pairs++
			s.add(CodeContentRangeOverlap, SeverityHigh, int64(iv.start), iv.path, iv.chunk,
				map[string]any{
					"section": section,
					"path_a":  maxOwner.path,
					"range_a": [2]uint64{maxOwner.start, maxOwner.end},
					"path_b":  iv.path,
					"range_b": [2]uint64{iv.start, iv.end},
				},
				"Section %d byte intervals overlap (double-view tampering): %s [%d,%d) vs %s [%d,%d)",
				section, maxOwner.path, maxOwner.start, maxOwner.end, iv.path, iv.start, iv.end)
		}
		if !haveOwner || iv.end > maxEnd {
			maxEnd = iv.end
			maxOwner = iv
			haveOwner = true
		}
	}
	return pairs
}

// scanUnreferencedGaps reports runs of bytes inside the audited coordinate
// span that no directory entry maps. For Section 0 the span is
// [contentBase, fileSize); for Section 1 it is [0, logicalEnd).
func (s *scanner) scanUnreferencedGaps(ivs []byteInterval, base, spanEnd uint64, section int) {
	if spanEnd < base {
		return
	}
	threshold := uint64(s.pol.MinHiddenGapBytes)
	sorted := make([]byteInterval, len(ivs))
	copy(sorted, ivs)
	sort.SliceStable(sorted, func(i, j int) bool { return sorted[i].start < sorted[j].start })

	cursor := base
	reportGap := func(gapStart, gapLen uint64, chunk int) {
		if gapLen < threshold {
			return
		}
		s.add(CodeHiddenIsolatedRegion, SeverityMedium, int64(gapStart), "", chunk,
			map[string]any{"section": section, "gap_start": gapStart, "gap_length": gapLen},
			"Section %d contains an unreferenced isolated byte region [%d,+%d) not covered by any directory entry",
			section, gapStart, gapLen)
	}

	for _, iv := range sorted {
		if iv.end <= base {
			continue
		}
		if iv.start > cursor {
			reportGap(cursor, iv.start-cursor, iv.chunk)
		}
		if iv.end > cursor {
			cursor = iv.end
		}
	}
	if cursor < spanEnd {
		reportGap(cursor, spanEnd-cursor, 0)
	}
}

func (s *scanner) findFile(name string) *ChmFile {
	for i := range s.files {
		if s.files[i].Name == name {
			return &s.files[i]
		}
	}
	return nil
}

// auditDataSpaceMetadata validates the LZXC ControlData and the
// Transform/.../ResetTable streams and enforces DataSpace placement rules.
func (s *scanner) auditDataSpaceMetadata() {
	for i := range s.files {
		f := &s.files[i]
		if strings.HasPrefix(f.Name, "::DataSpace/") && f.Section != 0 {
			s.add(CodeDataSpaceMetadataTamper, SeverityHigh, 0, f.Name, f.Chunk,
				map[string]any{"section": f.Section},
				"DataSpace metadata stream %q is mapped to content section %d; system metadata must be in uncompressed Section 0",
				f.Name, f.Section)
		}
	}

	control := s.findFile(pathControlData)
	content := s.findFile(pathContent)
	reset := s.findFile(pathResetTable)
	if control != nil {
		s.parseLzxcControlData(control)
	}
	if reset != nil {
		s.parseResetTable(reset, content)
	}
}

func (s *scanner) parseLzxcControlData(f *ChmFile) {
	b, absStart, ok := s.streamBytes(f)
	info := &ChmLzxcInfo{
		Path:         f.Name,
		StreamOffset: absStart,
		StreamLength: f.Length,
	}
	s.rep.Lzxc = info
	if !ok {
		return // range finding already emitted by auditSections
	}
	if len(b) < lzxcMinSize {
		s.add(CodeLzxcTruncated, SeverityHigh, absStart, f.Name, f.Chunk,
			map[string]any{"have": len(b), "need": lzxcMinSize},
			"ControlData stream %q is %d bytes; LZXC header requires at least %d", f.Name, len(b), lzxcMinSize)
		return
	}
	foundMagic := magicAt(b, offLzxcMagic)
	if foundMagic != magicLZXC {
		s.add(CodeLzxcMagicMismatch, SeverityCritical, absStart+offLzxcMagic, f.Name, f.Chunk,
			map[string]any{"found": foundMagic, "expected": magicLZXC},
			"ControlData %q missing LZXC magic at +4 (found %q)", f.Name, foundMagic)
		return
	}
	info.Count, _ = readU32(b, offLzxcCount)
	info.Version, _ = readU32(b, offLzxcVersion)
	info.ResetInterval, _ = readU32(b, offLzxcResetInterval)
	info.WindowSize, _ = readU32(b, offLzxcWindowSize)
	info.CacheSize, _ = readU32(b, offLzxcCacheSize)

	if info.ResetInterval == 0 || !isPowerOfTwo(info.ResetInterval) {
		s.add(CodeLzxcParamsInvalid, SeverityHigh, absStart+offLzxcResetInterval, f.Name, f.Chunk,
			map[string]any{"reset_interval": info.ResetInterval},
			"LZXC reset_interval %d is not a non-zero power of two (malformed reset interval can overflow unpackers)",
			info.ResetInterval)
	}
	if info.WindowSize == 0 || !isPowerOfTwo(info.WindowSize) {
		s.add(CodeLzxcParamsInvalid, SeverityHigh, absStart+offLzxcWindowSize, f.Name, f.Chunk,
			map[string]any{"window_size": info.WindowSize},
			"LZXC window_size %d is not a non-zero power of two", info.WindowSize)
	}
	if info.Version > 2 {
		s.add(CodeLzxcVersionUnexpected, SeverityLow, absStart+offLzxcVersion, f.Name, f.Chunk,
			map[string]any{"version": info.Version},
			"LZXC ControlData version %d is unexpected for MSCompressed (expected 2)", info.Version)
	}
}

func (s *scanner) parseResetTable(f *ChmFile, content *ChmFile) {
	b, absStart, ok := s.streamBytes(f)
	info := &ChmResetTableInfo{Path: f.Name, StreamOffset: absStart, Offsets: []uint64{}}
	s.rep.ResetTable = info
	if !ok {
		return
	}
	if len(b) < rtHeaderSize {
		s.add(CodeResetTableBoundsInvalid, SeverityCritical, absStart, f.Name, f.Chunk,
			map[string]any{"have": len(b), "need": rtHeaderSize},
			"ResetTable stream %q is %d bytes; header requires %d", f.Name, len(b), rtHeaderSize)
		return
	}

	info.Version, _ = readU32(b, offRTVersion)
	info.BlockCount, _ = readU32(b, offRTBlockCount)
	info.EntrySize, _ = readU32(b, offRTEntrySize)
	info.TableOffset, _ = readU32(b, offRTTableOffset)
	info.UncompressedLen, _ = readU64(b, offRTUncompressed)
	info.CompressedLen, _ = readU64(b, offRTCompressed)
	info.BlockLen, _ = readU64(b, offRTBlockLen)

	if info.Version != rtVersionExpected {
		s.add(CodeResetVersionInvalid, SeverityHigh, absStart+offRTVersion, f.Name, f.Chunk,
			map[string]any{"expected": rtVersionExpected, "found": info.Version},
			"ResetTable version must be %d, got %d", rtVersionExpected, info.Version)
	}
	if info.EntrySize != rtEntrySizeDefault {
		s.add(CodeResetEntrySizeInvalid, SeverityHigh, absStart+offRTEntrySize, f.Name, f.Chunk,
			map[string]any{"expected": rtEntrySizeDefault, "found": info.EntrySize},
			"ResetTable entry_size must be %d, got %d", rtEntrySizeDefault, info.EntrySize)
	}
	if info.BlockLen == 0 {
		s.add(CodeResetTableBoundsInvalid, SeverityHigh, absStart+offRTBlockLen, f.Name, f.Chunk,
			nil, "ResetTable block_len is zero")
	}
	if info.UncompressedLen == 0 || info.CompressedLen == 0 {
		s.add(CodeResetTableBoundsInvalid, SeverityMedium, absStart+offRTUncompressed, f.Name, f.Chunk,
			map[string]any{"uncompressed_len": info.UncompressedLen, "compressed_len": info.CompressedLen},
			"ResetTable uncompressed_len/compressed_len must be non-zero")
	}

	arrayBytes, mulOK := checkedMulU64(uint64(info.BlockCount), rtEntrySizeDefault)
	arrayEnd, addOK := checkedAddU64(uint64(info.TableOffset), arrayBytes)
	tableFits := mulOK && addOK &&
		uint64(info.TableOffset) >= rtHeaderSize &&
		arrayEnd <= uint64(len(b))
	if !tableFits {
		s.add(CodeResetTableBoundsInvalid, SeverityCritical, absStart+offRTTableOffset, f.Name, f.Chunk,
			map[string]any{
				"table_offset": info.TableOffset, "block_count": info.BlockCount,
				"entry_size": info.EntrySize, "stream_len": len(b), "array_end": arrayEnd,
			},
			"ResetTable offset array [table_offset=%d + %d*8] end=%d is outside the %d-byte stream or overlaps the header",
			info.TableOffset, info.BlockCount, arrayEnd, len(b))
	} else {
		var previous uint64
		for i := uint32(0); i < info.BlockCount; i++ {
			pos := int(info.TableOffset) + int(i)*rtEntrySizeDefault
			off, _ := readU64(b, pos)
			info.Offsets = append(info.Offsets, off)
			if i > 0 && off <= previous {
				s.add(CodeResetOffsetNotMonotonic, SeverityCritical,
					absStart+int64(pos), f.Name, f.Chunk,
					map[string]any{"index": i, "previous_offset": previous, "offset": off},
					"ResetTable reset offset[%d]=%d is not strictly increasing after offset[%d]=%d",
					i, off, i-1, previous)
			}
			previous = off
		}
	}

	// Reset offsets are positions inside the MSCompressed Content stream.
	boundary := info.CompressedLen
	if content != nil {
		if _, _, contentOK := s.streamBytes(content); contentOK {
			boundary = content.Length
			if info.CompressedLen != content.Length {
				s.add(CodeResetContentLengthMismatch, SeverityMedium,
					absStart+offRTCompressed, f.Name, f.Chunk,
					map[string]any{"reset_compressed_len": info.CompressedLen, "content_stream_len": content.Length},
					"ResetTable compressed_len %d does not match MSCompressed Content stream length %d",
					info.CompressedLen, content.Length)
			}
		}
	}
	for i, off := range info.Offsets {
		if off > boundary {
			pos := int(info.TableOffset) + int(i)*rtEntrySizeDefault
			s.add(CodeResetOffsetOutOfContent, SeverityCritical,
				absStart+int64(pos), f.Name, f.Chunk,
				map[string]any{"index": i, "offset": off, "content_boundary": boundary},
				"ResetTable offset[%d]=%d exceeds the Content compressed stream boundary %d",
				i, off, boundary)
		}
	}

	if info.CompressedLen > 0 {
		ratio := float64(info.UncompressedLen) / float64(info.CompressedLen)
		if ratio > s.pol.MaxInflationRatio {
			s.add(CodeInflationRatioExceeded, SeverityHigh,
				absStart+offRTUncompressed, f.Name, f.Chunk,
				map[string]any{
					"uncompressed_len": info.UncompressedLen,
					"compressed_len":   info.CompressedLen,
					"ratio":            ratio,
					"limit":            s.pol.MaxInflationRatio,
				},
				"Section 1 inferred inflation ratio %.1f:1 exceeds policy limit %.1f:1 (uncompressed=%d compressed=%d)",
				ratio, s.pol.MaxInflationRatio, info.UncompressedLen, info.CompressedLen)
		}
	}
	if info.UncompressedLen > 0 && s.section1LogicalEnd > info.UncompressedLen {
		s.add(CodeSection1LogicalBounds, SeverityHigh,
			absStart+offRTUncompressed, f.Name, f.Chunk,
			map[string]any{"section1_logical_end": s.section1LogicalEnd, "uncompressed_len": info.UncompressedLen},
			"Section 1 directory entries span %d logical bytes but ResetTable uncompressed_len is %d",
			s.section1LogicalEnd, info.UncompressedLen)
	}
}
