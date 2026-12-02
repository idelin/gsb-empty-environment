package chm

import (
	"bytes"
	"unicode/utf8"
)

// quickRefCheckpointIndices returns the entry indices that carry QuickRef
// offsets for a chunk with n entries and the ITSP density. The CHM QuickRef
// area contains one uint16 checkpoint offset per stride
// n = 1 + (1 << density) entries, with the first and last entries always
// represented. The table is anchored at the end of the chunk and written as
// little-endian uint16 offsets relative to the chunk start.
func quickRefCheckpointIndices(nEntries int, density uint32) []int {
	if nEntries <= 0 {
		return nil
	}
	shift := density
	if shift > 16 {
		shift = 16
	}
	stride := uint64(1) + (uint64(1) << shift)
	var indices []int
	for i := uint64(0); i*stride < uint64(nEntries); i++ {
		indices = append(indices, int(i*stride))
	}
	last := nEntries - 1
	if len(indices) == 0 || indices[len(indices)-1] != last {
		indices = append(indices, last)
	}
	return indices
}

// parseDirectory walks the physical chunk slots, validates the PMGL chain,
// the PMGI index graph, QuickRef tables and hidden orphan blocks, and collects
// all directory entries into s.files.
func (s *scanner) parseDirectory() {
	itsp := s.itsp
	data := s.data
	fileSize := uint64(len(data))
	hs1Off := uint64(s.hdr.HS1Offset)
	dirStart := hs1Off + itspHeaderSize
	chunkSize := uint64(itsp.ChunkSize)
	numChunks := int(itsp.NumChunks)
	contentOff := uint64(s.hdr.ContentOffset)
	dirEnd := dirStart + uint64(numChunks)*chunkSize

	dirInfo := &ChmDirectoryInfo{
		Chunks:    []ChmChunkInfo{},
		PmglChain: []int{},
		PmgiReach: []int{},
		Orphans:   []int{},
	}
	s.rep.Directory = dirInfo

	// Parse every declared physical chunk slot.
	for i := 0; i < numChunks; i++ {
		base := dirStart + uint64(i)*chunkSize
		if !rangeWithin(base, chunkSize, fileSize) {
			s.add(CodeFileRangeOutOfBounds, SeverityCritical, off64(base), "", i,
				map[string]any{"chunk": i, "offset": base, "chunk_size": chunkSize, "file_size": fileSize},
				"directory chunk %d at offset %d (%d bytes) is outside the file", i, base, chunkSize)
			continue
		}
		raw := data[base : base+chunkSize]
		pc := s.parseChunk(i, int64(base), raw, itsp.Density)
		s.chunks[i] = pc
		s.order = append(s.order, i)
	}

	s.walkPmglChain(itsp, dirInfo)

	// Orphan PMGL slots that the forward chain does not reach.
	for _, idx := range s.order {
		if idx < 0 {
			continue
		}
		pc := s.chunks[idx]
		if pc != nil && pc.info.Kind == magicPMGL && !pc.info.InPmglChain {
			s.add(CodePmglOrphanHiddenBlock, SeverityHigh, pc.info.FileOffset, "", idx,
				map[string]any{"entries": pc.info.EntryCount, "file_offset": pc.info.FileOffset},
				"PMGL chunk %d at offset %d is detached from the first_pmgl_chunk chain (hidden orphan directory block)",
				idx, pc.info.FileOffset)
			dirInfo.Orphans = append(dirInfo.Orphans, idx)
		}
	}

	// Scan the slack gap between the declared directory area and Section 0
	// start for signature-hidden directory blocks.
	if s.pol.scanSlackEnabled() && contentOff > dirEnd {
		s.scanSlackBlocks(dirEnd, contentOff, chunkSize, dirInfo)
	}

	// PMGI B-tree / index graph validation.
	if itsp.Depth >= 2 || itsp.RootIndexChunk >= 0 {
		s.walkPmgiGraph(itsp, dirInfo)
	}

	// Collect entries from every recovered PMGL (chain, orphan slots and
	// hidden slack blocks) so path/section audits see the full attack surface.
	for _, idx := range s.order {
		pc := s.chunks[idx]
		if pc == nil || pc.info.Kind != magicPMGL {
			continue
		}
		for ei, entry := range pc.entries {
			s.files = append(s.files, ChmFile{
				Name:     entry.name,
				Section:  uint32(entry.section),
				Offset:   entry.offset,
				Length:   entry.length,
				Chunk:    pc.info.Index,
				EntryIdx: ei,
			})
		}
	}
	dirInfo.EntryCount = len(s.files)

	// Materialize chunk info in a stable order (slots first, then slack).
	dirInfo.Chunks = dirInfo.Chunks[:0]
	for _, idx := range s.order {
		if pc := s.chunks[idx]; pc != nil {
			dirInfo.Chunks = append(dirInfo.Chunks, pc.info)
		}
	}
}

func (s *scanner) parseChunk(index int, fileOff int64, raw []byte, density uint32) *parsedChunk {
	pc := &parsedChunk{
		info: ChmChunkInfo{
			Index:      index,
			FileOffset: fileOff,
			PrevChunk:  -1,
			NextChunk:  -1,
		},
		raw: raw,
	}

	magic := magicAt(raw, offChunkMagic)
	switch magic {
	case magicPMGL:
		pc.info.Kind = magicPMGL
	case magicPMGI:
		pc.info.Kind = magicPMGI
	default:
		pc.info.Kind = "UNKNOWN"
		s.add(CodeChunkMagicMismatch, SeverityMedium, fileOff, "", index,
			map[string]any{"magic": magic},
			"directory chunk %d at offset %d has unrecognized magic %q (want PMGL/PMGI)",
			index, fileOff, magic)
		return pc
	}

	if tail, ok := readU32(raw, offChunkTailLen); ok {
		pc.info.TailLength = tail
	}
	if prev, ok := readU32(raw, offChunkPrev); ok {
		pc.info.PrevChunk = chunkRefToInt64(prev)
	}
	if next, ok := readU32(raw, offChunkNext); ok {
		pc.info.NextChunk = chunkRefToInt64(next)
	}
	if reserved, ok := readU32(raw, offChunkReserved); ok && reserved != 0 {
		s.add(CodeChunkReservedNonZero, SeverityLow, fileOff+offChunkReserved, "", index,
			map[string]any{"reserved": reserved},
			"directory chunk %d reserved field at +0x08 is 0x%08x (spec requires 0)", index, reserved)
	}

	csLen := len(raw)
	tail := int(pc.info.TailLength)
	entryEnd := csLen - tail
	if tail > csLen {
		s.add(CodeChunkTailInvalid, SeverityCritical, fileOff, "", index,
			map[string]any{"tail_length": tail, "chunk_size": csLen},
			"directory chunk %d tail/quickref length %d exceeds chunk size %d", index, tail, csLen)
		entryEnd = csLen
	} else if tail < 2 {
		s.add(CodeChunkTailInvalid, SeverityMedium, fileOff+offChunkTailLen, "", index,
			map[string]any{"tail_length": tail},
			"directory chunk %d tail/quickref area length %d is smaller than the minimum 2 bytes", index, tail)
	}
	if entryEnd < chunkHeaderSize {
		s.add(CodeChunkTailInvalid, SeverityHigh, fileOff, "", index,
			map[string]any{"entry_end": entryEnd, "header_size": chunkHeaderSize},
			"directory chunk %d declared tail area overlaps the 20-byte chunk header", index)
		entryEnd = chunkHeaderSize
	}
	if entryEnd > csLen {
		entryEnd = csLen
	}

	if pc.info.Kind == magicPMGL {
		s.parsePMGLEntries(pc, entryEnd)
	} else {
		s.parsePMGIIndex(pc, entryEnd)
	}
	pc.info.EntryCount = len(pc.entries) + len(pc.indexKeys)

	if pc.parseError == nil {
		s.validateQuickRef(pc, density, entryEnd)
	}
	if pc.info.Kind == magicPMGI && pc.parseError == nil {
		s.checkPMGIKeyOrder(pc)
	}
	return pc
}

func encintFindingCode(err error) FindingCode {
	switch err {
	case errEncintNonCanonical:
		return CodeEncintNonCanonical
	case errEncintOverflow:
		return CodeEncintOverflow
	case errEncintTruncated, errEncintEmptyWindow:
		return CodeEncintTruncated
	default:
		return CodeEncintTruncated
	}
}

func (s *scanner) parsePMGLEntries(pc *parsedChunk, entryEnd int) {
	raw := pc.raw
	p := offChunkEntries
	entryIdx := 0
	for p < entryEnd {
		recordStart := p
		nameLen, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"entry": entryIdx},
				"PMGL chunk %d entry %d name-length ENCINT decode failed: %v", pc.info.Index, entryIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos
		if nameLen > uint64(entryEnd-p) {
			s.add(CodeDirEntryTruncated, SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"entry": entryIdx, "name_length": nameLen, "remaining": entryEnd - p},
				"PMGL chunk %d entry %d name length %d exceeds %d remaining bytes",
				pc.info.Index, entryIdx, nameLen, entryEnd-p)
			pc.parseError = errEncintTruncated
			return
		}
		nameStart := p
		nameEnd := nameStart + int(nameLen)
		nameRaw := raw[nameStart:nameEnd]
		p = nameEnd

		section, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"entry": entryIdx, "field": "section"},
				"PMGL chunk %d entry %d section ENCINT decode failed: %v", pc.info.Index, entryIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos
		offset, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"entry": entryIdx, "field": "offset"},
				"PMGL chunk %d entry %d offset ENCINT decode failed: %v", pc.info.Index, entryIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos
		length, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"entry": entryIdx, "field": "length"},
				"PMGL chunk %d entry %d length ENCINT decode failed: %v", pc.info.Index, entryIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos

		name := string(nameRaw)
		if !utf8.Valid(nameRaw) {
			s.add(CodeDirNameInvalidUTF8, SeverityMedium, pc.info.FileOffset+int64(nameStart), name, pc.info.Index,
				nil, "PMGL chunk %d entry %d name is not valid UTF-8", pc.info.Index, entryIdx)
		}
		pc.entries = append(pc.entries, parsedEntry{
			name:      name,
			nameRaw:   nameRaw,
			nameStart: recordStart,
			nameEnd:   nameEnd,
			section:   section,
			offset:    offset,
			length:    length,
		})
		pc.recordStarts = append(pc.recordStarts, recordStart)
		entryIdx++
	}
}

func (s *scanner) parsePMGIIndex(pc *parsedChunk, entryEnd int) {
	raw := pc.raw
	p := offChunkEntries
	keyIdx := 0
	for p < entryEnd {
		recordStart := p
		nameLen, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"key": keyIdx},
				"PMGI chunk %d key %d name-length ENCINT decode failed: %v", pc.info.Index, keyIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos
		if nameLen > uint64(entryEnd-p) {
			s.add(CodeDirEntryTruncated, SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"key": keyIdx, "name_length": nameLen},
				"PMGI chunk %d key %d name length %d exceeds remaining bytes", pc.info.Index, keyIdx, nameLen)
			pc.parseError = errEncintTruncated
			return
		}
		nameStart := p
		nameEnd := nameStart + int(nameLen)
		keyRaw := raw[nameStart:nameEnd]
		p = nameEnd

		target, nextPos, err := decodeEncint(raw, p, entryEnd)
		if err != nil {
			s.add(encintFindingCode(err), SeverityHigh, pc.info.FileOffset+int64(p), "", pc.info.Index,
				map[string]any{"key": keyIdx, "field": "chunk_target"},
				"PMGI chunk %d key %d target chunk ENCINT decode failed: %v", pc.info.Index, keyIdx, err)
			pc.parseError = err
			return
		}
		p = nextPos

		key := string(keyRaw)
		if !utf8.Valid(keyRaw) {
			s.add(CodeDirNameInvalidUTF8, SeverityMedium, pc.info.FileOffset+int64(nameStart), key, pc.info.Index,
				nil, "PMGI chunk %d key %d is not valid UTF-8", pc.info.Index, keyIdx)
		}
		pc.indexKeys = append(pc.indexKeys, parsedIndexKey{
			key:      key,
			keyRaw:   keyRaw,
			target:   int64(target),
			keyStart: recordStart,
		})
		pc.recordStarts = append(pc.recordStarts, recordStart)
		keyIdx++
	}
}

// validateQuickRef checks that the trailing QuickRef uint16 checkpoint table
// only references offsets inside the chunk entry area and matches the parsed
// record starts for the density-derived checkpoints.
func (s *scanner) validateQuickRef(pc *parsedChunk, density uint32, entryEnd int) {
	raw := pc.raw
	cs := len(raw)
	tail := int(pc.info.TailLength)
	n := len(pc.recordStarts)
	if n == 0 || tail < 2 {
		return
	}
	indices := quickRefCheckpointIndices(n, density)
	qrBytes := 2 * len(indices)
	if qrBytes > tail {
		s.add(CodeQuickRefOutOfBounds, SeverityHigh, pc.info.FileOffset+int64(cs-tail), "", pc.info.Index,
			map[string]any{"quickref_bytes": qrBytes, "tail_length": tail},
			"chunk %d QuickRef table needs %d bytes but tail area only provides %d",
			pc.info.Index, qrBytes, tail)
		return
	}
	qrStart := cs - qrBytes
	for j, entryIndex := range indices {
		pos := qrStart + 2*j
		off, ok := readU16(raw, pos)
		if !ok {
			s.add(CodeQuickRefOutOfBounds, SeverityCritical, pc.info.FileOffset+int64(pos), "", pc.info.Index,
				nil, "chunk %d QuickRef entry at byte %d is truncated", pc.info.Index, pos)
			continue
		}
		if int(off) < chunkHeaderSize || int(off) >= entryEnd {
			s.add(CodeQuickRefOutOfBounds, SeverityHigh, pc.info.FileOffset+int64(pos), "", pc.info.Index,
				map[string]any{"quickref_offset": off, "entry_area": [2]int{chunkHeaderSize, entryEnd}, "checkpoint_entry": entryIndex},
				"chunk %d QuickRef offset %d (checkpoint entry %d) points outside entry area [%d,%d)",
				pc.info.Index, off, entryIndex, chunkHeaderSize, entryEnd)
			continue
		}
		if entryIndex < len(pc.recordStarts) && pc.recordStarts[entryIndex] != int(off) {
			s.add(CodeQuickRefMismatch, SeverityMedium, pc.info.FileOffset+int64(pos), "", pc.info.Index,
				map[string]any{"quickref_offset": off, "expected_offset": pc.recordStarts[entryIndex], "checkpoint_entry": entryIndex},
				"chunk %d QuickRef offset %d does not match entry %d start %d",
				pc.info.Index, off, entryIndex, pc.recordStarts[entryIndex])
		}
	}
}

func (s *scanner) checkPMGIKeyOrder(pc *parsedChunk) {
	keys := pc.indexKeys
	for i := 1; i < len(keys); i++ {
		prev := foldLower(keys[i-1].key)
		cur := foldLower(keys[i].key)
		if prev >= cur {
			s.add(CodePmgiKeyOrderViolation, SeverityHigh,
				pc.info.FileOffset+int64(keys[i].keyStart), keys[i].key, pc.info.Index,
				map[string]any{"previous_key": keys[i-1].key, "current_key": keys[i].key},
				"PMGI chunk %d keys are not strictly increasing case-insensitively: %q followed by %q",
				pc.info.Index, keys[i-1].key, keys[i].key)
		}
	}
}

func (s *scanner) walkPmglChain(itsp *ChmItspInfo, dirInfo *ChmDirectoryInfo) {
	numChunks := int(itsp.NumChunks)
	start := int(itsp.FirstPmglChunk)
	if start < 0 {
		s.add(CodePmglBrokenChain, SeverityCritical, 0, "", 0,
			nil, "ITSP first_pmgl_chunk is the nil sentinel; no PMGL chain to traverse")
		return
	}
	if start >= numChunks {
		s.add(CodePmglNextOutOfRange, SeverityCritical, 0, "", start,
			map[string]any{"first_pmgl_chunk": start, "num_chunks": numChunks},
			"first_pmgl_chunk %d is outside [0,%d)", start, numChunks-1)
		return
	}

	visited := map[int]bool{}
	expectedPrev := int64(-1)
	cur := start
	steps := 0
	maxSteps := numChunks + 2
	for {
		if cur < 0 {
			return // clean terminator
		}
		if cur >= numChunks {
			s.add(CodePmglNextOutOfRange, SeverityCritical, 0, "", cur,
				map[string]any{"chunk": cur, "num_chunks": numChunks},
				"PMGL chain references chunk number %d outside [0,%d)", cur, numChunks-1)
			return
		}
		if visited[cur] || steps > maxSteps {
			off := int64(0)
			if pc := s.chunks[cur]; pc != nil {
				off = pc.info.FileOffset
			}
			s.add(CodePmglChainCycle, SeverityCritical, off, "", cur,
				map[string]any{"visited": visitedCount(visited)},
				"PMGL next_chunk chain contains a cycle or excessive traversal at chunk %d", cur)
			return
		}
		pc := s.chunks[cur]
		if pc == nil || pc.info.Kind != magicPMGL {
			kind := "missing"
			badOff := int64(0)
			if pc != nil {
				kind = pc.info.Kind
				badOff = pc.info.FileOffset
			}
			s.add(CodePmglBrokenChain, SeverityHigh, badOff, "", cur,
				map[string]any{"kind": kind},
				"PMGL chain chunk %d is not a PMGL leaf (kind=%s)", cur, kind)
			return
		}

		visited[cur] = true
		pc.info.InPmglChain = true
		dirInfo.PmglChain = append(dirInfo.PmglChain, cur)

		if pc.info.PrevChunk != expectedPrev {
			s.add(CodePmglPrevLinkMismatch, SeverityHigh,
				pc.info.FileOffset+offChunkPrev, "", cur,
				map[string]any{"expected_prev": expectedPrev, "actual_prev": pc.info.PrevChunk},
				"PMGL chunk %d prev_chunk=%d is inconsistent with chain predecessor %d",
				cur, pc.info.PrevChunk, expectedPrev)
		}

		expectedPrev = int64(cur)
		steps++
		if pc.info.NextChunk < 0 {
			return
		}
		cur = int(pc.info.NextChunk)
	}
}

func visitedCount(m map[int]bool) int { return len(m) }

func (s *scanner) walkPmgiGraph(itsp *ChmItspInfo, dirInfo *ChmDirectoryInfo) {
	numChunks := int(itsp.NumChunks)
	root := int(itsp.RootIndexChunk)
	if itsp.Depth >= 2 && root < 0 {
		s.add(CodePmgiRootMissing, SeverityCritical,
			off64(uint64(s.hdr.HS1Offset))+offItspRootChunk, "", 0,
			map[string]any{"depth": itsp.Depth},
			"ITSP depth=%d requires a valid root PMGI chunk but root_index_chunk is nil", itsp.Depth)
		return
	}
	if root < 0 {
		return
	}
	if root >= numChunks {
		s.add(CodePmgiRootMissing, SeverityCritical,
			off64(uint64(s.hdr.HS1Offset))+offItspRootChunk, "", root,
			map[string]any{"root": root, "num_chunks": numChunks},
			"root_index_chunk %d is outside [0,%d)", root, numChunks-1)
		return
	}

	seenIndex := map[int]bool{}
	seenLeaf := map[int]bool{}
	queue := []int{root}
	for len(queue) > 0 {
		ci := queue[0]
		queue = queue[1:]
		if ci < 0 || ci >= numChunks {
			s.add(CodePmgiTargetInvalid, SeverityCritical, 0, "", ci,
				map[string]any{"target": ci, "num_chunks": numChunks},
				"PMGI graph references chunk %d outside [0,%d)", ci, numChunks-1)
			continue
		}
		if seenIndex[ci] {
			off := int64(0)
			if pc := s.chunks[ci]; pc != nil {
				off = pc.info.FileOffset
			}
			s.add(CodePmgiGraphCycle, SeverityCritical, off, "", ci, nil,
				"PMGI index graph contains a cycle at chunk %d", ci)
			continue
		}
		pc := s.chunks[ci]
		if pc == nil {
			s.add(CodePmgiTargetInvalid, SeverityCritical, 0, "", ci, nil,
				"PMGI root/index chunk %d was not parsed", ci)
			continue
		}
		if pc.info.Kind != magicPMGI {
			s.add(CodePmgiRootMissing, SeverityHigh, pc.info.FileOffset, "", ci,
				map[string]any{"kind": pc.info.Kind},
				"root/index chunk %d has magic %q, expected PMGI", ci, pc.info.Kind)
			continue
		}
		seenIndex[ci] = true
		pc.info.ReachableFromPMGI = true
		dirInfo.PmgiReach = append(dirInfo.PmgiReach, ci)

		for _, key := range pc.indexKeys {
			target := int(key.target)
			if target < 0 || target >= numChunks {
				s.add(CodePmgiTargetInvalid, SeverityHigh,
					pc.info.FileOffset+int64(key.keyStart), key.key, ci,
					map[string]any{"key": key.key, "target": target, "num_chunks": numChunks},
					"PMGI key %q in chunk %d targets chunk %d outside [0,%d)",
					key.key, ci, target, numChunks-1)
				continue
			}
			targetPC := s.chunks[target]
			if targetPC == nil {
				s.add(CodePmgiTargetInvalid, SeverityHigh, 0, key.key, ci,
					map[string]any{"target": target}, "PMGI key %q targets unparsed chunk %d", key.key, target)
				continue
			}
			switch targetPC.info.Kind {
			case magicPMGL:
				seenLeaf[target] = true
				targetPC.info.ReachableFromPMGI = true
				dirInfo.PmgiReach = append(dirInfo.PmgiReach, target)
			case magicPMGI:
				queue = append(queue, target)
			default:
				s.add(CodePmgiTargetInvalid, SeverityHigh, targetPC.info.FileOffset, key.key, ci,
					map[string]any{"key": key.key, "target": target, "kind": targetPC.info.Kind},
					"PMGI key %q points to chunk %d of kind %q; expected PMGL or PMGI",
					key.key, target, targetPC.info.Kind)
			}
		}
	}

	for _, leaf := range dirInfo.PmglChain {
		if !seenLeaf[leaf] {
			s.add(CodePmgiLeafUnreachable, SeverityMedium,
				s.chunks[leaf].info.FileOffset, "", leaf, nil,
				"PMGL leaf chunk %d is part of the chain but is not referenced by the PMGI index tree", leaf)
		}
	}
	for _, idx := range s.order {
		if idx < 0 {
			continue
		}
		pc := s.chunks[idx]
		if pc != nil && pc.info.Kind == magicPMGI && !seenIndex[idx] {
			s.add(CodePmgiOrphanBlock, SeverityHigh, pc.info.FileOffset, "", idx, nil,
				"PMGI chunk %d is present in the directory area but unreachable from root_index_chunk", idx)
			dirInfo.Orphans = append(dirInfo.Orphans, idx)
		}
	}
}

// scanSlackBlocks looks for PMGL/PMGI signatures in the unused gap between
// the declared directory area end and Content Section 0. Attackers hide
// auxiliary directory blocks there to bypass chain/index reachability.
func (s *scanner) scanSlackBlocks(dirEnd, contentOff, chunkSize uint64, dirInfo *ChmDirectoryInfo) {
	data := s.data
	if contentOff > uint64(len(data)) || dirEnd > contentOff {
		return
	}
	gapStart := int(dirEnd)
	gap := data[dirEnd:contentOff]
	type hit struct {
		absOff int
		magic  string
	}
	var hits []hit
	for _, sig := range []string{magicPMGL, magicPMGI} {
		search := gap
		base := 0
		for {
			rel := bytes.Index(search, []byte(sig))
			if rel < 0 {
				break
			}
			hits = append(hits, hit{absOff: gapStart + base + rel, magic: sig})
			consumed := rel + 4
			search = search[consumed:]
			base += consumed
		}
	}

	synthetic := -1000
	var claimed []int // absolute ranges [start,end) accepted as blocks
	for _, h := range hits {
		base := h.absOff
		end := base + int(chunkSize)
		if uint64(end) > uint64(len(data)) {
			continue
		}
		overlapsClaimed := false
		for _, c := range claimed {
			if base >= c && base < c+int(chunkSize) {
				overlapsClaimed = true
				break
			}
		}
		if overlapsClaimed {
			continue
		}
		raw := data[base:end]
		tail, tailOK := readU32(raw, offChunkTailLen)
		if tailOK && uint64(tail) > chunkSize {
			continue // implausible header
		}
		reserved, _ := readU32(raw, offChunkReserved)
		if reserved != 0 {
			continue
		}
		pc := s.parseChunk(synthetic, int64(base), raw, s.itsp.Density)
		pc.info.HiddenInSlack = true
		s.chunks[synthetic] = pc
		s.order = append(s.order, synthetic)
		claimed = append(claimed, base)
		if pc.info.Kind == magicPMGL {
			s.add(CodePmglOrphanHiddenBlock, SeverityHigh, int64(base), "", synthetic,
				map[string]any{"hidden_in_slack": true, "entries": pc.info.EntryCount},
				"hidden %s directory block at slack offset %d (between directory end and content offset) is detached from all chains",
				h.magic, base)
			dirInfo.Orphans = append(dirInfo.Orphans, synthetic)
		} else if pc.info.Kind == magicPMGI {
			s.add(CodePmgiOrphanBlock, SeverityHigh, int64(base), "", synthetic,
				map[string]any{"hidden_in_slack": true},
				"hidden PMGI index block at slack offset %d is unreachable from root_index_chunk", base)
			dirInfo.Orphans = append(dirInfo.Orphans, synthetic)
		}
		synthetic--
	}
}
