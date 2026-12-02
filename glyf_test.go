package woff2guard

import (
	"encoding/binary"
	"testing"
)

type testGlyfStream struct {
	version      uint32
	numGlyphs    uint16
	indexFormat  uint16
	contours     []int16
	points       []byte
	flags        []byte
	glyphs       []byte
	composites   []byte
	bboxes       []byte
	instructions []byte
}

func TestInspectGlyfTransformValid(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   2,
		indexFormat: 0,
		contours:    []int16{1, -1},
		points:      []byte{2},
		flags:       []byte{0, 0},
		composites:  []byte{0, 0, 0, 0, 0, 0},
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 6)
	if !report.Valid {
		t.Fatalf("InspectGlyfTransform() marked valid stream invalid: %v", report.Defects)
	}
	if report.NumGlyphs != 2 || report.IndexFormat != 0 {
		t.Fatalf("header = numGlyphs %d, indexFormat %d", report.NumGlyphs, report.IndexFormat)
	}
	if report.ExpectedLocaOrigLength != 6 {
		t.Fatalf("ExpectedLocaOrigLength = %d, want 6", report.ExpectedLocaOrigLength)
	}
}

func TestInspectGlyfTransformLocaLengthMismatch(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   2,
		indexFormat: 0,
		contours:    []int16{1, -1},
		points:      []byte{2},
		flags:       []byte{0, 0},
		composites:  []byte{0, 0, 0, 0, 0, 0},
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 8)
	if !report.HasCode(DefectGlyfLocaLengthMismatch) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectGlyfLocaLengthMismatch)
	}
}

func TestInspectGlyfTransformCompositeIndexOutOfRange(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   2,
		indexFormat: 0,
		contours:    []int16{1, -1},
		points:      []byte{2},
		flags:       []byte{0, 0},
		composites:  []byte{0, 0, 0, 2, 0, 0},
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 6)
	if !report.HasCode(DefectGlyfCompositeIndex) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectGlyfCompositeIndex)
	}
}

func TestInspectGlyfTransformNegativeContour(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   1,
		indexFormat: 1,
		contours:    []int16{-2},
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 8)
	if !report.HasCode(DefectGlyfContourNegative) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectGlyfContourNegative)
	}
}

func TestInspectGlyfTransform255UInt16NonCanonical(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   1,
		indexFormat: 0,
		contours:    []int16{1},
		points:      []byte{253, 0, 100},
		flags:       make([]byte, 100),
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 4)
	if !report.HasCode(Defect255UInt16NonCanonical) {
		t.Fatalf("defects = %v, want %s", report.Defects, Defect255UInt16NonCanonical)
	}
}

func TestInspectGlyfTransformDeclaredLengthMismatch(t *testing.T) {
	stream := buildTestGlyfStream(testGlyfStream{
		numGlyphs:   1,
		indexFormat: 0,
		contours:    []int16{1},
		points:      []byte{2},
		flags:       []byte{0, 0},
		bboxes:      []byte{0, 0, 0, 0},
	})

	report := InspectGlyfTransform(stream, 4, uint32(len(stream)+1))
	if !report.HasCode(DefectGlyfTransformLength) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectGlyfTransformLength)
	}
}

func buildTestGlyfStream(stream testGlyfStream) []byte {
	contours := make([]byte, 0, len(stream.contours)*2)
	for _, value := range stream.contours {
		var encoded [2]byte
		binary.BigEndian.PutUint16(encoded[:], uint16(value))
		contours = append(contours, encoded[:]...)
	}
	if stream.bboxes == nil {
		stream.bboxes = []byte{0, 0, 0, 0}
	}
	sizes := []uint32{
		uint32(len(contours)),
		uint32(len(stream.points)),
		uint32(len(stream.flags)),
		uint32(len(stream.glyphs)),
		uint32(len(stream.composites)),
		uint32(len(stream.bboxes)),
		uint32(len(stream.instructions)),
	}
	out := make([]byte, GlyfTransformHeaderSize)
	binary.BigEndian.PutUint32(out[0:4], stream.version)
	binary.BigEndian.PutUint16(out[4:6], stream.numGlyphs)
	binary.BigEndian.PutUint16(out[6:8], stream.indexFormat)
	for i, size := range sizes {
		binary.BigEndian.PutUint32(out[8+i*4:12+i*4], size)
	}
	out = append(out, contours...)
	out = append(out, stream.points...)
	out = append(out, stream.flags...)
	out = append(out, stream.glyphs...)
	out = append(out, stream.composites...)
	out = append(out, stream.bboxes...)
	out = append(out, stream.instructions...)
	return out
}
