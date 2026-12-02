package chm

import (
	"math"
)

// off64 converts a validated file offset to int64 for report use.
func off64(v uint64) int64 {
	if v > math.MaxInt64 {
		return math.MaxInt64
	}
	return int64(v)
}

// parseHeader validates the 96-byte ITSF main header, the Header Section
// Table, Header Section 0 (file size) and the 84-byte ITSP directory
// header. It populates s.hdr and, when the ITSP header is structurally
// readable, s.itsp and s.itspUsable.
func (s *scanner) parseHeader() {
	data := s.data
	n := uint64(len(data))
	h := &ChmHeaderInfo{InputSize: int64(n)}
	s.hdr = h
	s.rep.Header = h

	if len(data) < itsfHeaderSize {
		if len(data) >= 4 && magicAt(data, 0) != magicITSF {
			s.add(CodeItsfMagicMismatch, SeverityCritical, 0, "", 0,
				map[string]any{"found": magicAt(data, 0)},
				"ITSF magic mismatch: expected %q (0x49545346), found %q",
				magicITSF, magicAt(data, 0))
		} else {
			s.add(CodeItsfHeaderTruncated, SeverityCritical, 0, "", 0,
				map[string]any{"need": itsfHeaderSize, "have": len(data)},
				"ITSF main header truncated: need %d bytes, input has %d",
				itsfHeaderSize, len(data))
		}
		return
	}

	h.Magic = magicAt(data, offItsfMagic)
	if h.Magic != magicITSF {
		s.add(CodeItsfMagicMismatch, SeverityCritical, off64(offItsfMagic), "", 0,
			map[string]any{"found": h.Magic, "expected": magicITSF},
			"ITSF magic mismatch: expected %q (big-endian 0x49545346), found %q",
			magicITSF, h.Magic)
		return
	}

	h.Version, _ = readU32(data, offItsfVersion)
	if h.Version != 3 {
		s.add(CodeItsfVersionUnsupported, SeverityHigh, off64(offItsfVersion), "", 0,
			map[string]any{"expected": 3, "found": h.Version},
			"ITSF version must be 3, got %d", h.Version)
	}

	h.HeaderLength, _ = readU32(data, offItsfHeaderLength)
	if h.HeaderLength != itsfHeaderSize {
		s.add(CodeItsfHeaderLengthInvalid, SeverityHigh, off64(offItsfHeaderLength), "", 0,
			map[string]any{"expected": itsfHeaderSize, "found": h.HeaderLength},
			"ITSF header_length must be %d, got %d", itsfHeaderSize, h.HeaderLength)
	}

	hs0Off, _ := readU64(data, offItsfHS0Offset)
	hs0Len, _ := readU64(data, offItsfHS0Length)
	hs1Off, _ := readU64(data, offItsfHS1Offset)
	hs1Len, _ := readU64(data, offItsfHS1Length)
	contentOff, _ := readU64(data, offItsfContentOffset)

	h.HS0Offset = off64(hs0Off)
	h.HS0Length = off64(hs0Len)
	h.HS1Offset = off64(hs1Off)
	h.HS1Length = off64(hs1Len)
	h.ContentOffset = off64(contentOff)

	mainRegion := headerRegion{name: "ITSF main header", off: 0, length: itsfHeaderSize}
	hs0Region := headerRegion{name: "Header Section 0", off: hs0Off, length: hs0Len}
	hs1Region := headerRegion{name: "Header Section 1 (ITSP directory)", off: hs1Off, length: hs1Len}
	regions := []headerRegion{mainRegion, hs0Region, hs1Region}

	// Bounds validation for every declared header region.
	for _, r := range regions {
		if !rangeWithin(r.off, r.length, n) {
			s.add(CodeHeaderRegionOutOfBounds, SeverityCritical, off64(r.off), "", 0,
				map[string]any{"region": r.name, "offset": r.off, "length": r.length, "file_size": n},
				"%s region [%d, +%d) is outside file of %d bytes", r.name, r.off, r.length, n)
		}
	}
	if contentOff > n {
		s.add(CodeHeaderRegionOutOfBounds, SeverityCritical, off64(contentOff), "", 0,
			map[string]any{"region": "Content Section 0", "offset": contentOff, "file_size": n},
			"Content Section 0 offset %d is beyond file size %d", contentOff, n)
	}

	// Pairwise non-overlap of the main header and the two header sections.
	for i := 0; i < len(regions); i++ {
		for j := i + 1; j < len(regions); j++ {
			a, b := regions[i], regions[j]
			if a.length == 0 || b.length == 0 {
				continue
			}
			aEnd := a.off + a.length
			bEnd := b.off + b.length
			if intervalsOverlap(a.off, aEnd, b.off, bEnd) {
				s.add(CodeHeaderRegionOverlap, SeverityCritical, off64(minU64(a.off, b.off)), "", 0,
					map[string]any{
						"region_a": a.name, "offset_a": a.off, "end_a": aEnd,
						"region_b": b.name, "offset_b": b.off, "end_b": bEnd,
					},
					"header regions overlap: %s [%d,%d) and %s [%d,%d)",
					a.name, a.off, aEnd, b.name, b.off, bEnd)
			}
		}
	}

	// Header Section 0: fixed 24-byte structure carrying the total file size.
	if hs0Len < headerSection0Len {
		s.add(CodeHS0LengthInvalid, SeverityMedium, off64(hs0Off), "", 0,
			map[string]any{"expected_min": headerSection0Len, "found": hs0Len},
			"Header Section 0 length %d is smaller than the required %d bytes", hs0Len, headerSection0Len)
	}
	if rangeWithin(hs0Off, headerSection0Len, n) {
		fileSize, ok := readU64(data, int(hs0Off)+offHS0FileSize)
		if ok {
			h.HS0FileSize = off64(fileSize)
			if fileSize != n {
				s.add(CodeHS0FileSizeMismatch, SeverityHigh,
					off64(hs0Off)+offHS0FileSize, "", 0,
					map[string]any{"declared_file_size": fileSize, "actual_size": n},
					"Header Section 0 file_size %d does not match input length %d",
					fileSize, n)
			}
		}
	}

	// Header Section 1: the 84-byte ITSP directory header.
	if !rangeWithin(hs1Off, itspHeaderSize, n) {
		s.add(CodeHeaderRegionOutOfBounds, SeverityCritical, off64(hs1Off), "", 0,
			map[string]any{"region": "ITSP header", "offset": hs1Off, "need": itspHeaderSize, "file_size": n},
			"ITSP directory header (%d bytes) at offset %d is not fully inside the file",
			itspHeaderSize, hs1Off)
		return
	}
	s.parseItsp(hs1Off, contentOff, n)
}

type headerRegion struct {
	name   string
	off    uint64
	length uint64
}

func minU64(a, b uint64) uint64 {
	if a < b {
		return a
	}
	return b
}

// parseItsp validates the ITSP directory header and its chunk address map.
func (s *scanner) parseItsp(hs1Off, contentOff, fileSize uint64) {
	data := s.data
	off := int(hs1Off)
	info := &ChmItspInfo{}
	s.itsp = info
	if s.hdr != nil {
		s.hdr.ITSP = info
	}

	magic := magicAt(data, off+offItspMagic)
	if magic != magicITSP {
		s.add(CodeItspMagicMismatch, SeverityCritical, off64(hs1Off), "", 0,
			map[string]any{"found": magic, "expected": magicITSP},
			"ITSP directory header magic mismatch: expected %q, found %q at offset %d",
			magicITSP, magic, hs1Off)
	}

	version, _ := readU32(data, off+offItspVersion)
	info.Version = version
	if version != 1 {
		s.add(CodeItspVersionUnsupported, SeverityHigh, off64(hs1Off)+offItspVersion, "", 0,
			map[string]any{"expected": 1, "found": version},
			"ITSP version must be 1, got %d", version)
	}

	headerLength, _ := readU32(data, off+offItspHeaderLength)
	info.HeaderLength = headerLength
	if headerLength != itspHeaderSize {
		s.add(CodeItspHeaderLengthInvalid, SeverityHigh, off64(hs1Off)+offItspHeaderLength, "", 0,
			map[string]any{"expected": itspHeaderSize, "found": headerLength},
			"ITSP header_length must be %d, got %d", itspHeaderSize, headerLength)
	}

	chunkSize, _ := readU32(data, off+offItspChunkSize)
	density, _ := readU32(data, off+offItspDensity)
	depth, _ := readU32(data, off+offItspDepth)
	rootRaw, _ := readU32(data, off+offItspRootChunk)
	firstRaw, _ := readU32(data, off+offItspFirstPMGL)
	lastRaw, _ := readU32(data, off+offItspLastPMGL)
	numChunks, _ := readU32(data, off+offItspNumChunks)
	langID, _ := readU32(data, off+offItspLanguageID)

	info.ChunkSize = chunkSize
	info.Density = density
	info.Depth = depth
	info.NumChunks = numChunks
	info.LanguageID = langID
	if guidBytes, ok := readBytes(data, off+offItspGUID, 16); ok {
		info.GUID = formatGUID(guidBytes)
	}

	info.RootIndexChunk = chunkRefToInt64(rootRaw)
	info.FirstPmglChunk = chunkRefToInt64(firstRaw)
	info.LastPmglChunk = chunkRefToInt64(lastRaw)

	usable := magic == magicITSP && version == 1 && headerLength == itspHeaderSize

	if chunkSize == 0 {
		s.add(CodeItspChunkSizeInvalid, SeverityCritical, off64(hs1Off)+offItspChunkSize, "", 0,
			nil, "ITSP chunk_size must be positive, got 0")
		usable = false
	} else if chunkSize > 1<<20 {
		// Very large chunks are legal on paper but make the uint16 QuickRef
		// offsets and gateway memory bounds meaningless; flag as anomaly.
		s.add(CodeItspChunkSizeInvalid, SeverityMedium, off64(hs1Off)+offItspChunkSize, "", 0,
			map[string]any{"chunk_size": chunkSize, "limit_hint": 1 << 20},
			"ITSP chunk_size %d is unusually large", chunkSize)
	}

	if depth < 1 {
		s.add(CodeItspDepthInvalid, SeverityHigh, off64(hs1Off)+offItspDepth, "", 0,
			map[string]any{"found": depth}, "ITSP index tree depth must be >= 1, got %d", depth)
		usable = false
	}

	// Density drives the QuickRef checkpoint stride (1 + 2^density); a value
	// above 64 would make every stride arithmetic meaningless.
	if density > 64 {
		s.add(CodeItspDensityInvalid, SeverityLow, off64(hs1Off)+offItspDensity, "", 0,
			map[string]any{"density": density},
			"ITSP density %d is outside the plausible range [0,64]", density)
	}

	if numChunks == 0 {
		s.add(CodeItspChunkRangeInvalid, SeverityCritical, off64(hs1Off)+offItspNumChunks, "", 0,
			nil, "ITSP num_chunks must be positive")
		usable = false
	}

	// Chunk reference range checks (0xFFFFFFFF is the nil/terminator sentinel).
	if numChunks > 0 {
		checkRef := func(raw uint32, field string, required bool) int64 {
			if raw == nilChunk {
				if required {
					s.add(CodeItspChunkRangeInvalid, SeverityHigh,
						off64(hs1Off)+int64(fieldOffset(field)), "", 0,
						map[string]any{"field": field, "value": raw},
						"ITSP %s must reference a chunk in [0,%d), got nil sentinel",
						field, numChunks-1)
					usable = false
				}
				return -1
			}
			if uint64(raw) >= uint64(numChunks) {
				s.add(CodeItspChunkRangeInvalid, SeverityCritical,
					off64(hs1Off)+int64(fieldOffset(field)), "", 0,
					map[string]any{"field": field, "chunk": raw, "num_chunks": numChunks},
					"ITSP %s chunk number %d is outside [0,%d)", field, raw, numChunks-1)
				usable = false
			}
			return int64(raw)
		}
		info.RootIndexChunk = checkRef(rootRaw, "root_index_chunk", depth >= 2)
		info.FirstPmglChunk = checkRef(firstRaw, "first_pmgl_chunk", true)
		info.LastPmglChunk = checkRef(lastRaw, "last_pmgl_chunk", true)
	}

	// Core address invariant: HS1.offset + 84 + num_chunks*chunk_size
	// must not pass Content Section 0 start.
	dirStart := hs1Off + itspHeaderSize
	chunkBytes, mulOK := checkedMulU64(uint64(numChunks), uint64(chunkSize))
	dirEnd, addOK := checkedAddU64(dirStart, chunkBytes)
	info.DirAreaStart = off64(dirStart)
	if mulOK && addOK {
		info.DirAreaEnd = off64(dirEnd)
		if dirEnd > contentOff {
			s.add(CodeItspDirectoryAreaOverflow, SeverityCritical, off64(contentOff), "", 0,
				map[string]any{
					"hs1_offset": hs1Off, "itsp_header": itspHeaderSize,
					"num_chunks": numChunks, "chunk_size": chunkSize,
					"dir_area_end": dirEnd, "content_offset": contentOff,
				},
				"directory area end %d (HS1 %d + 84 + %d*%d) exceeds content_offset %d",
				dirEnd, hs1Off, numChunks, chunkSize, contentOff)
			usable = false
		}
		if dirEnd > fileSize {
			s.add(CodeItspDirectoryAreaOverflow, SeverityCritical, off64(dirEnd), "", 0,
				map[string]any{"dir_area_end": dirEnd, "file_size": fileSize},
				"directory area end %d exceeds file size %d", dirEnd, fileSize)
			usable = false
		}
	} else {
		s.add(CodeItspDirectoryAreaOverflow, SeverityCritical, off64(hs1Off), "", 0,
			map[string]any{"num_chunks": numChunks, "chunk_size": chunkSize},
			"directory area size arithmetic overflow (num_chunks=%d chunk_size=%d)",
			numChunks, chunkSize)
		usable = false
	}

	s.itspUsable = usable
}

func chunkRefToInt64(v uint32) int64 {
	if v == nilChunk {
		return -1
	}
	return int64(v)
}

func fieldOffset(field string) int {
	switch field {
	case "root_index_chunk":
		return offItspRootChunk
	case "first_pmgl_chunk":
		return offItspFirstPMGL
	case "last_pmgl_chunk":
		return offItspLastPMGL
	default:
		return offItspNumChunks
	}
}

func checkedAddU64(a, b uint64) (uint64, bool) {
	if a > ^uint64(0)-b {
		return 0, false
	}
	return a + b, true
}

func readBytes(b []byte, off, n int) ([]byte, bool) {
	if off < 0 || n < 0 || off+n > len(b) {
		return nil, false
	}
	return b[off : off+n], true
}

// formatGUID renders a 16-byte Windows GUID (mixed-endian) as
// {XXXXXXXX-XXXX-XXXX-XXXX-XXXXXXXXXXXX}.
func formatGUID(raw []byte) string {
	if len(raw) != 16 {
		return ""
	}
	d1 := uint32(raw[0]) | uint32(raw[1])<<8 | uint32(raw[2])<<16 | uint32(raw[3])<<24
	d2 := uint16(raw[4]) | uint16(raw[5])<<8
	d3 := uint16(raw[6]) | uint16(raw[7])<<8
	return sprintf("{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
		d1, d2, d3, raw[8], raw[9], raw[10], raw[11], raw[12], raw[13], raw[14], raw[15])
}
