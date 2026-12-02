package woff2guard

import (
	"encoding/binary"
	"fmt"
	"math/bits"
)

const GlyfTransformHeaderSize = 36

const (
	compositeArgWords     uint16 = 0x0001
	compositeMore         uint16 = 0x0020
	compositeScale        uint16 = 0x0008
	compositeXYScale      uint16 = 0x0040
	compositeTwoByTwo     uint16 = 0x0080
	compositeInstructions uint16 = 0x0100
)

// GlyfTransformReport is the result of inspecting a decompressed WOFF2 glyf
// transformation stream.
type GlyfTransformReport struct {
	Valid                   bool
	TransformLength         uint64
	Version                 uint32
	NumGlyphs               uint16
	IndexFormat             uint16
	NContourStreamSize      uint32
	NPointsStreamSize       uint32
	FlagStreamSize          uint32
	GlyphStreamSize         uint32
	CompositeStreamSize     uint32
	BBoxStreamSize          uint32
	InstructionStreamSize   uint32
	NContourStreamOffset    uint64
	NPointsStreamOffset     uint64
	FlagStreamOffset        uint64
	GlyphStreamOffset       uint64
	CompositeStreamOffset   uint64
	BBoxStreamOffset        uint64
	InstructionStreamOffset uint64
	BBoxBitmapLength        uint64
	ExpectedLocaOrigLength  uint64
	Defects                 []Defect
}

// HasDefects reports whether inspection found any fatal defect.
func (r GlyfTransformReport) HasDefects() bool {
	return len(r.Defects) != 0
}

// HasCode reports whether a specific defect code was found.
func (r GlyfTransformReport) HasCode(code DefectCode) bool {
	return hasDefect(r.Defects, code)
}

// Err returns an error containing all defects, or nil for a valid report.
func (r GlyfTransformReport) Err() error {
	return validationError(r.Defects)
}

// InspectGlyfTransform validates a decompressed WOFF2 glyf transform stream.
// locaOrigLength must be the origLength declared for the paired loca table.
// An optional declared transform length may be supplied; it is checked against
// both the supplied byte stream and the sum of the substream lengths.
func InspectGlyfTransform(data []byte, locaOrigLength uint32, declaredTransformLength ...uint32) GlyfTransformReport {
	report := GlyfTransformReport{
		TransformLength:         uint64(len(data)),
		ExpectedLocaOrigLength:  0,
		NContourStreamOffset:    GlyfTransformHeaderSize,
		NPointsStreamOffset:     0,
		FlagStreamOffset:        0,
		GlyphStreamOffset:       0,
		CompositeStreamOffset:   0,
		BBoxStreamOffset:        0,
		InstructionStreamOffset: 0,
	}
	add := func(code DefectCode, offset uint64, message string) {
		report.Defects = append(report.Defects, Defect{
			Code:    code,
			Offset:  offset,
			Message: message,
		})
	}

	if len(data) < GlyfTransformHeaderSize {
		add(DefectGlyfTransformTruncated, uint64(len(data)), "stream is shorter than the 36-byte transformed glyf header")
		return report
	}

	report.Version = binary.BigEndian.Uint32(data[0:4])
	report.NumGlyphs = binary.BigEndian.Uint16(data[4:6])
	report.IndexFormat = binary.BigEndian.Uint16(data[6:8])
	report.NContourStreamSize = binary.BigEndian.Uint32(data[8:12])
	report.NPointsStreamSize = binary.BigEndian.Uint32(data[12:16])
	report.FlagStreamSize = binary.BigEndian.Uint32(data[16:20])
	report.GlyphStreamSize = binary.BigEndian.Uint32(data[20:24])
	report.CompositeStreamSize = binary.BigEndian.Uint32(data[24:28])
	report.BBoxStreamSize = binary.BigEndian.Uint32(data[28:32])
	report.InstructionStreamSize = binary.BigEndian.Uint32(data[32:36])

	report.NPointsStreamOffset = uint64(GlyfTransformHeaderSize) + uint64(report.NContourStreamSize)
	report.FlagStreamOffset = report.NPointsStreamOffset + uint64(report.NPointsStreamSize)
	report.GlyphStreamOffset = report.FlagStreamOffset + uint64(report.FlagStreamSize)
	report.CompositeStreamOffset = report.GlyphStreamOffset + uint64(report.GlyphStreamSize)
	report.BBoxStreamOffset = report.CompositeStreamOffset + uint64(report.CompositeStreamSize)
	report.InstructionStreamOffset = report.BBoxStreamOffset + uint64(report.BBoxStreamSize)

	expectedTransformLength := report.InstructionStreamOffset + uint64(report.InstructionStreamSize)
	if expectedTransformLength != uint64(len(data)) {
		add(DefectGlyfStreamSizeMismatch, uint64(len(data)), fmt.Sprintf("substream lengths plus the 36-byte header total %d bytes, stream has %d", expectedTransformLength, len(data)))
	}
	if expectedTransformLength > uint64(len(data)) {
		add(DefectGlyfStreamOverflow, uint64(len(data)), "declared substreams extend beyond the supplied glyf stream")
	}
	if len(declaredTransformLength) != 0 {
		declared := uint64(declaredTransformLength[0])
		if declared != uint64(len(data)) || declared != expectedTransformLength {
			add(DefectGlyfTransformLength, uint64(len(data)), fmt.Sprintf("declared transformLength %d, supplied bytes %d, computed length %d", declared, len(data), expectedTransformLength))
		}
	}

	if report.Version != 0 {
		add(DefectGlyfVersion, 0, fmt.Sprintf("transformed glyf version is %d, want 0", report.Version))
	}
	if report.NumGlyphs == 0 {
		add(DefectGlyfNoGlyphs, 4, "numGlyphs must be greater than zero")
	}
	if report.IndexFormat != 0 && report.IndexFormat != 1 {
		add(DefectGlyfIndexFormat, 6, fmt.Sprintf("indexFormat is %d, want 0 or 1", report.IndexFormat))
	} else {
		width := uint64(2)
		if report.IndexFormat == 1 {
			width = 4
		}
		report.ExpectedLocaOrigLength = (uint64(report.NumGlyphs) + 1) * width
		if uint64(locaOrigLength) != report.ExpectedLocaOrigLength {
			add(DefectGlyfLocaLengthMismatch, 6, fmt.Sprintf("loca origLength is %d, want %d for numGlyphs=%d and indexFormat=%d", locaOrigLength, report.ExpectedLocaOrigLength, report.NumGlyphs, report.IndexFormat))
		}
	}

	expectedContourSize := uint64(report.NumGlyphs) * 2
	if uint64(report.NContourStreamSize) != expectedContourSize {
		add(DefectGlyfContourStreamSize, report.NContourStreamOffset, fmt.Sprintf("nContour stream is %d bytes, want %d", report.NContourStreamSize, expectedContourSize))
	}

	contourData, contourComplete := boundedStream(data, report.NContourStreamOffset, report.NContourStreamSize)
	if !contourComplete {
		add(DefectGlyfStreamOverflow, report.NContourStreamOffset, "nContour stream extends beyond the supplied data")
	}
	composites := make([]int, 0)
	var contourTotal uint64
	for pos := 0; pos+2 <= len(contourData); pos += 2 {
		glyphIndex := pos / 2
		contours := int16(binary.BigEndian.Uint16(contourData[pos : pos+2]))
		if contours < -1 {
			add(DefectGlyfContourNegative, report.NContourStreamOffset+uint64(pos), fmt.Sprintf("glyph %d has numberOfContours %d", glyphIndex, contours))
			continue
		}
		if contours == -1 {
			if glyphIndex < int(report.NumGlyphs) {
				composites = append(composites, glyphIndex)
			}
			continue
		}
		contourTotal += uint64(contours)
	}

	pointsData, pointsComplete := boundedStream(data, report.NPointsStreamOffset, report.NPointsStreamSize)
	if !pointsComplete {
		add(DefectGlyfStreamOverflow, report.NPointsStreamOffset, "nPoints stream extends beyond the supplied data")
	}
	var pointValues uint64
	var totalPoints uint64
	for pos := 0; pos < len(pointsData); {
		value, consumed, err := Decode255UInt16(pointsData[pos:])
		if err != nil {
			if decodeErr, ok := err.(*DecodeError); ok {
				add(decodeErr.Code, report.NPointsStreamOffset+uint64(pos+decodeErr.Offset), decodeErr.Message)
			} else {
				add(Defect255UInt16Truncated, report.NPointsStreamOffset+uint64(pos), err.Error())
			}
			break
		}
		pointValues++
		totalPoints += uint64(value)
		pos += consumed
	}
	if pointValues != contourTotal {
		add(DefectGlyfPointsCount, report.NPointsStreamOffset, fmt.Sprintf("nPoints stream has %d values, contours require %d", pointValues, contourTotal))
	}
	if uint64(report.FlagStreamSize) != totalPoints {
		add(DefectGlyfFlagCount, report.FlagStreamOffset, fmt.Sprintf("flag stream is %d bytes, decoded contours require %d point flags", report.FlagStreamSize, totalPoints))
	}

	if _, complete := boundedStream(data, report.FlagStreamOffset, report.FlagStreamSize); !complete {
		add(DefectGlyfStreamOverflow, report.FlagStreamOffset, "flag stream extends beyond the supplied data")
	}
	if _, complete := boundedStream(data, report.GlyphStreamOffset, report.GlyphStreamSize); !complete {
		add(DefectGlyfStreamOverflow, report.GlyphStreamOffset, "glyph stream extends beyond the supplied data")
	}

	compositeData, compositeComplete := boundedStream(data, report.CompositeStreamOffset, report.CompositeStreamSize)
	if !compositeComplete {
		add(DefectGlyfStreamOverflow, report.CompositeStreamOffset, "composite stream extends beyond the supplied data")
	}
	cursor := 0
	for _, glyphIndex := range composites {
		consumed, ok := inspectComposite(compositeData[cursor:], report.NumGlyphs, glyphIndex, report.CompositeStreamOffset+uint64(cursor), add)
		if !ok {
			cursor = len(compositeData)
			break
		}
		cursor += consumed
	}
	if cursor != len(compositeData) {
		add(DefectGlyfCompositeStream, report.CompositeStreamOffset+uint64(cursor), fmt.Sprintf("composite stream has %d unconsumed bytes", len(compositeData)-cursor))
	}

	bitmapLength := uint64(4 * ((uint64(report.NumGlyphs) + 31) / 32))
	report.BBoxBitmapLength = bitmapLength
	bboxData, bboxComplete := boundedStream(data, report.BBoxStreamOffset, report.BBoxStreamSize)
	if !bboxComplete {
		add(DefectGlyfStreamOverflow, report.BBoxStreamOffset, "bbox stream extends beyond the supplied data")
	}
	if uint64(report.BBoxStreamSize) < bitmapLength {
		add(DefectGlyfBBoxBitmap, report.BBoxStreamOffset, fmt.Sprintf("bbox stream is %d bytes, bitmap requires %d", report.BBoxStreamSize, bitmapLength))
	} else if int(bitmapLength) <= len(bboxData) {
		var present uint64
		for _, value := range bboxData[:bitmapLength] {
			present += uint64(bits.OnesCount8(value))
		}
		expectedBBoxSize := bitmapLength + present*8
		if uint64(report.BBoxStreamSize) != expectedBBoxSize {
			add(DefectGlyfBBoxData, report.BBoxStreamOffset, fmt.Sprintf("bbox stream is %d bytes, bitmap and %d boxes require %d", report.BBoxStreamSize, present, expectedBBoxSize))
		}
	}

	if _, complete := boundedStream(data, report.InstructionStreamOffset, report.InstructionStreamSize); !complete {
		add(DefectGlyfStreamOverflow, report.InstructionStreamOffset, "instruction stream extends beyond the supplied data")
	}

	report.Valid = len(report.Defects) == 0
	return report
}

func inspectComposite(data []byte, numGlyphs uint16, glyphIndex int, absoluteOffset uint64, add func(DefectCode, uint64, string)) (int, bool) {
	cursor := 0
	for component := 0; ; component++ {
		if cursor+4 > len(data) {
			add(DefectGlyfCompositeTruncated, absoluteOffset+uint64(cursor), fmt.Sprintf("glyph %d component %d is truncated", glyphIndex, component))
			return cursor, false
		}
		flags := binary.BigEndian.Uint16(data[cursor : cursor+2])
		index := binary.BigEndian.Uint16(data[cursor+2 : cursor+4])
		if index >= numGlyphs {
			add(DefectGlyfCompositeIndex, absoluteOffset+uint64(cursor), fmt.Sprintf("glyph %d component references glyph %d, but numGlyphs is %d", glyphIndex, index, numGlyphs))
		}
		if flags&(compositeScale|compositeXYScale|compositeTwoByTwo) != 0 {
			scaleFlags := flags & (compositeScale | compositeXYScale | compositeTwoByTwo)
			if scaleFlags != compositeScale && scaleFlags != compositeXYScale && scaleFlags != compositeTwoByTwo {
				add(DefectGlyfCompositeFlags, absoluteOffset+uint64(cursor), fmt.Sprintf("glyph %d component has conflicting scale flags 0x%04x", glyphIndex, flags))
			}
		}
		size := 4
		if flags&compositeArgWords != 0 {
			size += 4
		} else {
			size += 2
		}
		switch {
		case flags&compositeTwoByTwo != 0:
			size += 8
		case flags&compositeXYScale != 0:
			size += 4
		case flags&compositeScale != 0:
			size += 2
		}
		if cursor+size > len(data) {
			add(DefectGlyfCompositeTruncated, absoluteOffset+uint64(cursor), fmt.Sprintf("glyph %d component %d payload is truncated", glyphIndex, component))
			return cursor, false
		}
		cursor += size
		if flags&compositeInstructions != 0 && flags&compositeMore != 0 {
			add(DefectGlyfCompositeFlags, absoluteOffset+uint64(cursor-size), fmt.Sprintf("glyph %d sets WE_HAVE_INSTRUCTIONS before its final component", glyphIndex))
		}
		if flags&compositeMore == 0 {
			return cursor, true
		}
	}
}

func boundedStream(data []byte, offset uint64, size uint32) ([]byte, bool) {
	if offset > uint64(len(data)) {
		return nil, false
	}
	available := uint64(len(data)) - offset
	if uint64(size) > available {
		return data[offset:], false
	}
	return data[offset : offset+uint64(size)], true
}
