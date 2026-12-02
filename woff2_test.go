package woff2guard

import (
	"encoding/binary"
	"testing"
)

type testTable struct {
	tag       string
	version   uint8
	origLen   uint32
	transform *uint32
}

func TestInspectWoff2Valid(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "head", version: 0, origLen: 4},
	}, []byte{0xde, 0xad, 0xbe, 0xef})

	report := InspectWoff2(file)
	if !report.Valid {
		t.Fatalf("InspectWoff2() marked valid file invalid: %v", report.Defects)
	}
	if len(report.Tables) != 1 || report.Tables[0].Tag != "head" {
		t.Fatalf("tables = %+v, want one head table", report.Tables)
	}
	if report.DirectoryEnd != 50 || report.CompressedOffset != 50 {
		t.Fatalf("directory end = %d, compressed offset = %d", report.DirectoryEnd, report.CompressedOffset)
	}
	if err := report.Err(); err != nil {
		t.Fatalf("valid report Err() = %v", err)
	}
}

func TestInspectWoff2UIntBase128LeadingZero(t *testing.T) {
	file := makeRawWOFF2(t, 1, []byte{1, 0x80, 0x01}, []byte{0, 0, 0, 0}, 32)
	report := InspectWoff2(file)
	if !report.HasCode(DefectUIntBase128LeadingZero) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectUIntBase128LeadingZero)
	}
}

func TestInspectWoff2UIntBase128Overflow(t *testing.T) {
	file := makeRawWOFF2(t, 1, []byte{1, 0x90, 0x80, 0x80, 0x80, 0x00}, []byte{0, 0, 0, 0}, 32)
	report := InspectWoff2(file)
	if !report.HasCode(DefectUIntBase128Overflow) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectUIntBase128Overflow)
	}
}

func TestInspectWoff2TotalSfntSizeTooSmall(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "head", version: 0, origLen: 100},
	}, []byte{0, 0, 0, 0})
	binary.BigEndian.PutUint32(file[16:20], 24)

	report := InspectWoff2(file)
	if !report.HasCode(DefectTotalSfntTooSmall) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectTotalSfntTooSmall)
	}
	if !report.HasCode(DefectTotalSfntMismatch) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectTotalSfntMismatch)
	}
}

func TestInspectWoff2GlyfLocaVersionMismatch(t *testing.T) {
	glyfTransformLength := uint32(36)
	file := makeTestWOFF2(t, []testTable{
		{tag: "glyf", version: 0, origLen: 4, transform: &glyfTransformLength},
		{tag: "loca", version: 3, origLen: 4},
	}, []byte{0, 0, 0, 0})

	report := InspectWoff2(file)
	if !report.HasCode(DefectGlyfLocaVersionMismatch) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectGlyfLocaVersionMismatch)
	}
}

func TestInspectWoff2MetadataPrivateOverlap(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "head", version: 0, origLen: 4},
	}, []byte{1, 2, 3, 4})
	for len(file) < 68 {
		file = append(file, 0)
	}
	binary.BigEndian.PutUint32(file[8:12], uint32(len(file)))
	binary.BigEndian.PutUint32(file[28:32], 56)
	binary.BigEndian.PutUint32(file[32:36], 8)
	binary.BigEndian.PutUint32(file[36:40], 8)
	binary.BigEndian.PutUint32(file[40:44], 56)
	binary.BigEndian.PutUint32(file[44:48], 4)

	report := InspectWoff2(file)
	if !report.HasCode(DefectMetadataPrivateOverlap) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectMetadataPrivateOverlap)
	}
}

func TestInspectWoff2CanonicalMetadataAndPrivateLayout(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "head", version: 0, origLen: 4},
	}, []byte{1, 2, 3, 4})
	for len(file) < 68 {
		file = append(file, 0)
	}
	binary.BigEndian.PutUint32(file[8:12], uint32(len(file)))
	binary.BigEndian.PutUint32(file[28:32], 56)
	binary.BigEndian.PutUint32(file[32:36], 8)
	binary.BigEndian.PutUint32(file[36:40], 8)
	binary.BigEndian.PutUint32(file[40:44], 64)
	binary.BigEndian.PutUint32(file[44:48], 4)

	report := InspectWoff2(file)
	if !report.Valid {
		t.Fatalf("canonical metadata/private layout rejected: %v", report.Defects)
	}
}

func TestInspectWoff2RejectsNonPrintableCustomTag(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "\x01abc", version: 0, origLen: 4},
	}, []byte{0, 0, 0, 0})

	report := InspectWoff2(file)
	if !report.HasCode(DefectTagNotPrintable) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectTagNotPrintable)
	}
}

func TestInspectWoff2RejectsDuplicateTag(t *testing.T) {
	file := makeTestWOFF2(t, []testTable{
		{tag: "head", version: 0, origLen: 4},
		{tag: "head", version: 0, origLen: 4},
	}, []byte{0, 0, 0, 0})

	report := InspectWoff2(file)
	if !report.HasCode(DefectDuplicateTag) {
		t.Fatalf("defects = %v, want %s", report.Defects, DefectDuplicateTag)
	}
}

func TestInspectWoff2GlyfLocaUsesKnownTags(t *testing.T) {
	glyfTransformLength := uint32(36)
	file := makeTestWOFF2(t, []testTable{
		{tag: "glyf", version: 0, origLen: 4, transform: &glyfTransformLength},
		{tag: "loca", version: 0, origLen: 4, transform: uint32Ptr(0)},
	}, []byte{0, 0, 0, 0})

	report := InspectWoff2(file)
	if !report.Valid {
		t.Fatalf("valid glyf/loca directory rejected: %v", report.Defects)
	}
	if report.Tables[0].TagIndex != 10 || report.Tables[1].TagIndex != 11 {
		t.Fatalf("tag indices = %d, %d, want 10, 11", report.Tables[0].TagIndex, report.Tables[1].TagIndex)
	}
}

func makeTestWOFF2(t *testing.T, tables []testTable, compressed []byte) []byte {
	t.Helper()
	directory := make([]byte, 0)
	sfntSize := uint64(12) + uint64(len(tables))*16
	for _, table := range tables {
		entry := encodeTableDirectoryEntry(t, table)
		directory = append(directory, entry...)
		sfntSize += align4(uint64(table.origLen))
	}
	return makeRawWOFF2(t, uint16(len(tables)), directory, compressed, uint32(sfntSize))
}

func makeRawWOFF2(t *testing.T, numTables uint16, directory, compressed []byte, totalSfntSize uint32) []byte {
	t.Helper()
	length := Woff2HeaderSize + len(directory) + len(compressed)
	file := make([]byte, length)
	binary.BigEndian.PutUint32(file[0:4], Woff2Signature)
	binary.BigEndian.PutUint32(file[4:8], flavorTrueType)
	binary.BigEndian.PutUint32(file[8:12], uint32(length))
	binary.BigEndian.PutUint16(file[12:14], numTables)
	binary.BigEndian.PutUint16(file[14:16], 0)
	binary.BigEndian.PutUint32(file[16:20], totalSfntSize)
	binary.BigEndian.PutUint32(file[20:24], uint32(len(compressed)))
	binary.BigEndian.PutUint16(file[24:26], 1)
	binary.BigEndian.PutUint16(file[26:28], 0)
	copy(file[Woff2HeaderSize:], directory)
	copy(file[Woff2HeaderSize+len(directory):], compressed)
	return file
}

func encodeTableDirectoryEntry(t *testing.T, table testTable) []byte {
	t.Helper()
	tagIndex, known := testTagIndex(table.tag)
	flags := byte(0)
	if known {
		flags = tagIndex
	} else {
		flags = 63
	}
	flags |= table.version << 6
	entry := []byte{flags}
	if !known {
		if len(table.tag) != 4 {
			t.Fatalf("custom tag %q is not four bytes", table.tag)
		}
		entry = append(entry, []byte(table.tag)...)
	}
	entry = append(entry, encodeUIntBase128(table.origLen)...)
	if table.transform != nil {
		entry = append(entry, encodeUIntBase128(*table.transform)...)
	}
	return entry
}

func testTagIndex(tag string) (byte, bool) {
	for index, known := range knownTableTags {
		if known == tag {
			return byte(index), true
		}
	}
	return 0, false
}

func encodeUIntBase128(value uint32) []byte {
	groups := []byte{byte(value & 0x7f)}
	for value >>= 7; value != 0; value >>= 7 {
		groups = append(groups, byte(value&0x7f))
	}
	for i := 1; i < len(groups); i++ {
		groups[i] |= 0x80
	}
	encoded := make([]byte, len(groups))
	for i := range groups {
		encoded[i] = groups[len(groups)-1-i]
	}
	return encoded
}

func uint32Ptr(value uint32) *uint32 {
	return &value
}
