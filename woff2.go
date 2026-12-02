package woff2guard

import (
	"encoding/binary"
	"fmt"
)

const (
	Woff2HeaderSize        = 48
	Woff2Signature  uint32 = 0x774f4632
)

const (
	flavorTrueType   uint32 = 0x00010000
	flavorOpenType   uint32 = 0x4f54544f
	flavorCollection uint32 = 0x74746366
)

var knownTableTags = [63]string{
	"cmap", "head", "hhea", "hmtx", "maxp", "name", "OS/2", "post",
	"cvt ", "fpgm", "glyf", "loca", "prep", "CFF ", "VORG", "EBDT",
	"EBLC", "gasp", "hdmx", "kern", "LTSH", "PCLT", "VDMX", "vhea",
	"vmtx", "BASE", "GDEF", "GPOS", "GSUB", "EBSC", "JSTF", "MATH",
	"CBDT", "CBLC", "COLR", "CPAL", "SVG ", "sbix", "acnt", "avar",
	"bdat", "bloc", "bsln", "cvar", "fdsc", "feat", "fmtx", "fvar",
	"gvar", "hsty", "just", "lcar", "mort", "morx", "opbd", "prop",
	"trak", "Zapf", "Silf", "Glat", "Gloc", "Feat", "Sill",
}

// Woff2Header is the decoded 48-byte WOFF2 main header.
type Woff2Header struct {
	Signature           uint32
	Flavor              uint32
	Length              uint32
	NumTables           uint16
	Reserved            uint16
	TotalSfntSize       uint32
	TotalCompressedSize uint32
	MajorVersion        uint16
	MinorVersion        uint16
	MetaOffset          uint32
	MetaLength          uint32
	MetaOrigLength      uint32
	PrivOffset          uint32
	PrivLength          uint32
}

// Woff2Table is one parsed TableDirectoryEntry.
type Woff2Table struct {
	Index              int
	Tag                string
	TagIndex           uint8
	CustomTag          bool
	TransformVersion   uint8
	OrigLength         uint32
	HasTransformLength bool
	TransformLength    uint32
	DirectoryOffset    uint64
}

// Woff2Report is the result of inspecting the structural invariants of a
// raw WOFF2 file. Valid is true only when Defects is empty.
type Woff2Report struct {
	Valid            bool
	FileLength       uint64
	Header           Woff2Header
	Tables           []Woff2Table
	DirectoryEnd     uint64
	CompressedOffset uint64
	CompressedLength uint32
	Defects          []Defect
}

// HasDefects reports whether inspection found any fatal defect.
func (r Woff2Report) HasDefects() bool {
	return len(r.Defects) != 0
}

// HasCode reports whether a specific defect code was found.
func (r Woff2Report) HasCode(code DefectCode) bool {
	return hasDefect(r.Defects, code)
}

// Err returns an error containing all defects, or nil for a valid report.
func (r Woff2Report) Err() error {
	return validationError(r.Defects)
}

// InspectWoff2 statically validates a raw WOFF2 file without decompressing the
// Brotli payload. It checks header, directory, transform metadata, SFNT sizing,
// and the canonical block layout.
func InspectWoff2(data []byte) Woff2Report {
	report := Woff2Report{FileLength: uint64(len(data))}
	add := func(code DefectCode, offset uint64, tag, message string) {
		report.Defects = append(report.Defects, Defect{
			Code:    code,
			Offset:  offset,
			Tag:     tag,
			Message: message,
		})
	}
	if len(data) < Woff2HeaderSize {
		add(DefectHeaderTruncated, uint64(len(data)), "", "file is shorter than the 48-byte WOFF2 header")
		return report
	}

	header := readWoff2Header(data)
	report.Header = header

	if header.Signature != Woff2Signature {
		add(DefectSignature, 0, "", fmt.Sprintf("signature is 0x%08x, want 0x%08x", header.Signature, Woff2Signature))
	}
	if header.Flavor != flavorTrueType && header.Flavor != flavorOpenType && header.Flavor != flavorCollection {
		add(DefectFlavor, 4, "", fmt.Sprintf("unsupported flavor 0x%08x", header.Flavor))
	}
	if uint64(header.Length) != uint64(len(data)) {
		add(DefectLengthMismatch, 8, "", fmt.Sprintf("header length %d does not match file length %d", header.Length, len(data)))
	}
	if header.NumTables == 0 {
		add(DefectNoTables, 12, "", "numTables must be greater than zero")
	}
	if header.Reserved != 0 {
		add(DefectReservedNonZero, 14, "", "reserved field must be zero")
	}
	if header.TotalSfntSize&3 != 0 {
		add(DefectTotalSfntAlignment, 16, "", "totalSfntSize must be four-byte aligned")
	}
	minimumSfntSize := uint64(12) + uint64(header.NumTables)*16
	if uint64(header.TotalSfntSize) < minimumSfntSize {
		add(DefectTotalSfntTooSmall, 16, "", fmt.Sprintf("totalSfntSize %d is smaller than SFNT header and directory size %d", header.TotalSfntSize, minimumSfntSize))
	}

	offset := uint64(Woff2HeaderSize)
	seenTags := make(map[string]struct{}, int(header.NumTables))
	completeDirectory := true
	var sfntSize uint64

	for i := 0; i < int(header.NumTables); i++ {
		if offset >= uint64(len(data)) {
			add(DefectDirectoryTruncated, offset, "", fmt.Sprintf("missing flags byte for table %d", i))
			completeDirectory = false
			break
		}
		flagsOffset := offset
		flags := data[offset]
		offset++
		tagIndex := flags & 0x3f
		version := flags >> 6
		customTag := tagIndex == 63
		tag := ""
		if !customTag {
			tag = knownTableTags[tagIndex]
		} else {
			if offset+4 > uint64(len(data)) {
				add(DefectDirectoryTruncated, offset, "", fmt.Sprintf("missing custom tag for table %d", i))
				completeDirectory = false
				break
			}
			tagBytes := data[offset : offset+4]
			tag = string(tagBytes)
			offset += 4
			if !printableASCII(tagBytes) {
				add(DefectTagNotPrintable, offset-4, tag, "custom tag contains non-printable ASCII")
			}
		}
		if _, exists := seenTags[tag]; exists {
			add(DefectDuplicateTag, flagsOffset, tag, "table tag appears more than once")
		}
		seenTags[tag] = struct{}{}

		origLength, consumed, err := DecodeUIntBase128(data[offset:])
		if err != nil {
			appendDecodeDefect(&report.Defects, err, offset, tag)
			completeDirectory = false
			break
		}
		offset += uint64(consumed)

		hasTransformLength := false
		var transformLength uint32
		switch tag {
		case "glyf", "loca":
			switch version {
			case 0:
				hasTransformLength = true
			case 3:
			default:
				add(DefectTransformVersion, flagsOffset, tag, fmt.Sprintf("glyf/loca transform version %d is not supported", version))
				completeDirectory = false
			}
		default:
			if version != 0 {
				add(DefectTransformVersion, flagsOffset, tag, fmt.Sprintf("non-glyf/loca table has unsupported transform version %d", version))
				completeDirectory = false
			}
		}
		if hasTransformLength {
			transformLength, consumed, err = DecodeUIntBase128(data[offset:])
			if err != nil {
				appendDecodeDefect(&report.Defects, err, offset, tag)
				completeDirectory = false
				break
			}
			offset += uint64(consumed)
		}
		report.Tables = append(report.Tables, Woff2Table{
			Index:              i,
			Tag:                tag,
			TagIndex:           tagIndex,
			CustomTag:          customTag,
			TransformVersion:   version,
			OrigLength:         origLength,
			HasTransformLength: hasTransformLength,
			TransformLength:    transformLength,
			DirectoryOffset:    flagsOffset,
		})
		if !completeDirectory {
			break
		}
	}
	report.DirectoryEnd = offset
	report.CompressedOffset = offset
	report.CompressedLength = header.TotalCompressedSize

	if completeDirectory {
		sfntSize = uint64(12) + uint64(header.NumTables)*16
		for _, table := range report.Tables {
			sfntSize += align4(uint64(table.OrigLength))
		}
		if sfntSize != uint64(header.TotalSfntSize) {
			add(DefectTotalSfntMismatch, 16, "", fmt.Sprintf("table lengths reconstruct to %d bytes, header declares %d", sfntSize, header.TotalSfntSize))
		}
		checkGlyfLocaDirectory(report.Tables, &report.Defects)
	}

	checkBlocks(data, &report, add)
	report.Valid = len(report.Defects) == 0
	return report
}

func readWoff2Header(data []byte) Woff2Header {
	return Woff2Header{
		Signature:           binary.BigEndian.Uint32(data[0:4]),
		Flavor:              binary.BigEndian.Uint32(data[4:8]),
		Length:              binary.BigEndian.Uint32(data[8:12]),
		NumTables:           binary.BigEndian.Uint16(data[12:14]),
		Reserved:            binary.BigEndian.Uint16(data[14:16]),
		TotalSfntSize:       binary.BigEndian.Uint32(data[16:20]),
		TotalCompressedSize: binary.BigEndian.Uint32(data[20:24]),
		MajorVersion:        binary.BigEndian.Uint16(data[24:26]),
		MinorVersion:        binary.BigEndian.Uint16(data[26:28]),
		MetaOffset:          binary.BigEndian.Uint32(data[28:32]),
		MetaLength:          binary.BigEndian.Uint32(data[32:36]),
		MetaOrigLength:      binary.BigEndian.Uint32(data[36:40]),
		PrivOffset:          binary.BigEndian.Uint32(data[40:44]),
		PrivLength:          binary.BigEndian.Uint32(data[44:48]),
	}
}

func checkGlyfLocaDirectory(tables []Woff2Table, defects *[]Defect) {
	var glyf, loca *Woff2Table
	for i := range tables {
		switch tables[i].Tag {
		case "glyf":
			if glyf == nil {
				glyf = &tables[i]
			}
		case "loca":
			if loca == nil {
				loca = &tables[i]
			}
		}
	}
	add := func(code DefectCode, offset uint64, tag, message string) {
		*defects = append(*defects, Defect{Code: code, Offset: offset, Tag: tag, Message: message})
	}
	if glyf == nil && loca == nil {
		return
	}
	if glyf == nil || loca == nil {
		add(DefectGlyfLocaPair, 48, "", "glyf and loca tables must be present as a pair")
		return
	}
	if glyf.TransformVersion != loca.TransformVersion {
		add(DefectGlyfLocaVersionMismatch, loca.DirectoryOffset, "loca", fmt.Sprintf("glyf transform version is %d but loca is %d", glyf.TransformVersion, loca.TransformVersion))
	}
	if loca.TransformVersion == 0 && loca.TransformLength != 0 {
		add(DefectLocaTransformLength, loca.DirectoryOffset, "loca", "transformed loca must have transformLength zero")
	}
	if glyf.TransformVersion == 0 && glyf.TransformLength < GlyfTransformHeaderSize {
		add(DefectGlyfTransformLengthTooSmall, glyf.DirectoryOffset, "glyf", fmt.Sprintf("transformed glyf length %d is smaller than its 36-byte header", glyf.TransformLength))
	}
}

func checkBlocks(data []byte, report *Woff2Report, add func(DefectCode, uint64, string, string)) {
	fileLength := report.FileLength
	header := &report.Header
	compressedStart := report.CompressedOffset
	compressedEnd := compressedStart + uint64(header.TotalCompressedSize)

	if compressedStart > fileLength || compressedEnd > fileLength {
		add(DefectCompressedBounds, compressedStart, "", fmt.Sprintf("compressed data range [%d,%d) exceeds file length %d", compressedStart, compressedEnd, fileLength))
	}

	metaPresent := header.MetaOffset != 0 || header.MetaLength != 0 || header.MetaOrigLength != 0
	privPresent := header.PrivOffset != 0 || header.PrivLength != 0
	metaOffset := uint64(header.MetaOffset)
	metaEnd := metaOffset + uint64(header.MetaLength)
	privOffset := uint64(header.PrivOffset)
	privEnd := privOffset + uint64(header.PrivLength)

	if metaPresent && (header.MetaOffset == 0 || header.MetaLength == 0 || header.MetaOrigLength == 0) {
		add(DefectMetadataFields, 28, "", "metadata offset and both lengths must be non-zero when metadata is present")
	}
	if privPresent && (header.PrivOffset == 0 || header.PrivLength == 0) {
		add(DefectPrivateFields, 40, "", "private offset and length must be non-zero when private data is present")
	}
	if metaPresent {
		if header.MetaOffset&3 != 0 {
			add(DefectBlockAlignment, metaOffset, "meta", "metadata offset is not four-byte aligned")
		}
		if metaEnd > fileLength {
			add(DefectBlockBounds, metaOffset, "meta", fmt.Sprintf("metadata range [%d,%d) exceeds file length %d", metaOffset, metaEnd, fileLength))
		}
	}
	if privPresent {
		if header.PrivOffset&3 != 0 {
			add(DefectBlockAlignment, privOffset, "priv", "private data offset is not four-byte aligned")
		}
		if privEnd > fileLength {
			add(DefectBlockBounds, privOffset, "priv", fmt.Sprintf("private data range [%d,%d) exceeds file length %d", privOffset, privEnd, fileLength))
		}
	}

	if metaPresent && privPresent && metaOffset < privEnd && privOffset < metaEnd {
		add(DefectMetadataPrivateOverlap, metaOffset, "", fmt.Sprintf("metadata range [%d,%d) overlaps private range [%d,%d)", metaOffset, metaEnd, privOffset, privEnd))
	}
	if metaPresent && metaOffset < compressedEnd {
		add(DefectBlockOverlap, metaOffset, "meta", "metadata starts before compressed data ends")
	}
	if privPresent {
		previousEnd := compressedEnd
		if metaPresent && metaEnd > previousEnd {
			previousEnd = metaEnd
		}
		if privOffset < previousEnd {
			add(DefectBlockOverlap, privOffset, "priv", "private data starts before the preceding block ends")
		}
	}

	expectedMetaOffset := align4(compressedEnd)
	if metaPresent && metaOffset != expectedMetaOffset {
		if metaOffset < expectedMetaOffset {
			add(DefectBlockOrder, metaOffset, "meta", fmt.Sprintf("metadata offset %d precedes the canonical offset %d", metaOffset, expectedMetaOffset))
		} else {
			add(DefectBlockGap, metaOffset, "meta", fmt.Sprintf("metadata offset %d leaves a gap from %d", metaOffset, expectedMetaOffset))
		}
	}
	if metaPresent && metaOffset >= compressedEnd && metaOffset <= fileLength {
		checkPadding(data, compressedEnd, metaOffset, "meta", add)
	}

	expectedPrivOffset := align4(compressedEnd)
	if metaPresent {
		expectedPrivOffset = align4(metaEnd)
	}
	if privPresent && privOffset != expectedPrivOffset {
		if privOffset < expectedPrivOffset {
			add(DefectBlockOrder, privOffset, "priv", fmt.Sprintf("private offset %d precedes the canonical offset %d", privOffset, expectedPrivOffset))
		} else {
			add(DefectBlockGap, privOffset, "priv", fmt.Sprintf("private offset %d leaves a gap from %d", privOffset, expectedPrivOffset))
		}
	}
	if privPresent && privOffset >= expectedPrivOffset && privOffset <= fileLength {
		padStart := compressedEnd
		if metaPresent && metaEnd > padStart {
			padStart = metaEnd
		}
		checkPadding(data, padStart, privOffset, "priv", add)
	}

	finalEnd := compressedEnd
	if metaPresent {
		finalEnd = metaEnd
	}
	if privPresent {
		finalEnd = privEnd
	}
	if finalEnd > fileLength {
		add(DefectBlockBounds, finalEnd, "", "last declared block extends beyond the file")
	} else if finalEnd < fileLength {
		add(DefectTrailingData, finalEnd, "", fmt.Sprintf("%d unaccounted bytes follow the last declared block", fileLength-finalEnd))
	}
}

func checkPadding(data []byte, start, end uint64, tag string, add func(DefectCode, uint64, string, string)) {
	if end <= start || end > uint64(len(data)) {
		return
	}
	for i := start; i < end; i++ {
		if data[i] != 0 {
			add(DefectPaddingNonZero, i, tag, "alignment padding contains non-zero bytes")
			return
		}
	}
}

func printableASCII(data []byte) bool {
	for _, b := range data {
		if b < 0x20 || b > 0x7e {
			return false
		}
	}
	return true
}

func align4(value uint64) uint64 {
	return (value + 3) &^ 3
}

func appendDecodeDefect(defects *[]Defect, err error, absoluteOffset uint64, tag string) {
	decodeErr, ok := err.(*DecodeError)
	if !ok {
		*defects = append(*defects, Defect{
			Code:    DefectUIntBase128Truncated,
			Offset:  absoluteOffset,
			Tag:     tag,
			Message: err.Error(),
		})
		return
	}
	*defects = append(*defects, Defect{
		Code:    decodeErr.Code,
		Offset:  absoluteOffset + uint64(decodeErr.Offset),
		Tag:     tag,
		Message: decodeErr.Message,
	})
}
