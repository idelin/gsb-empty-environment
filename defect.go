package woff2guard

import (
	"fmt"
	"strings"
)

// DefectCode is a stable, machine-readable identifier for a rejected
// structural condition in a WOFF2 file or transformed glyf stream.
type DefectCode string

const (
	DefectHeaderTruncated             DefectCode = "woff2.header_truncated"
	DefectSignature                   DefectCode = "woff2.bad_signature"
	DefectFlavor                      DefectCode = "woff2.bad_flavor"
	DefectLengthMismatch              DefectCode = "woff2.length_mismatch"
	DefectNoTables                    DefectCode = "woff2.no_tables"
	DefectReservedNonZero             DefectCode = "woff2.reserved_nonzero"
	DefectTotalSfntAlignment          DefectCode = "woff2.total_sfnt_unaligned"
	DefectTotalSfntTooSmall           DefectCode = "woff2.total_sfnt_too_small"
	DefectTotalSfntMismatch           DefectCode = "woff2.total_sfnt_mismatch"
	DefectDirectoryTruncated          DefectCode = "woff2.directory_truncated"
	DefectUIntBase128LeadingZero      DefectCode = "woff2.uint_base128_leading_zero"
	DefectUIntBase128TooLong          DefectCode = "woff2.uint_base128_too_long"
	DefectUIntBase128Overflow         DefectCode = "woff2.uint_base128_overflow"
	DefectUIntBase128Truncated        DefectCode = "woff2.uint_base128_truncated"
	DefectTagNotPrintable             DefectCode = "woff2.tag_not_printable"
	DefectDuplicateTag                DefectCode = "woff2.duplicate_tag"
	DefectTransformVersion            DefectCode = "woff2.unsupported_transform_version"
	DefectGlyfLocaPair                DefectCode = "woff2.glyf_loca_pair"
	DefectGlyfLocaVersionMismatch     DefectCode = "woff2.glyf_loca_version_mismatch"
	DefectLocaTransformLength         DefectCode = "woff2.loca_transform_length"
	DefectGlyfTransformLengthTooSmall DefectCode = "woff2.glyf_transform_length_too_small"
	DefectCompressedBounds            DefectCode = "woff2.compressed_data_bounds"
	DefectMetadataFields              DefectCode = "woff2.metadata_fields"
	DefectPrivateFields               DefectCode = "woff2.private_fields"
	DefectBlockAlignment              DefectCode = "woff2.block_unaligned"
	DefectBlockBounds                 DefectCode = "woff2.block_bounds"
	DefectBlockOrder                  DefectCode = "woff2.block_order"
	DefectBlockOverlap                DefectCode = "woff2.block_overlap"
	DefectMetadataPrivateOverlap      DefectCode = "woff2.metadata_private_overlap"
	DefectBlockGap                    DefectCode = "woff2.block_gap"
	DefectPaddingNonZero              DefectCode = "woff2.padding_nonzero"
	DefectTrailingData                DefectCode = "woff2.trailing_data"
)

const (
	DefectGlyfTransformTruncated DefectCode = "glyf.transform_truncated"
	DefectGlyfVersion            DefectCode = "glyf.bad_version"
	DefectGlyfNoGlyphs           DefectCode = "glyf.no_glyphs"
	DefectGlyfIndexFormat        DefectCode = "glyf.bad_index_format"
	DefectGlyfStreamSizeMismatch DefectCode = "glyf.stream_size_mismatch"
	DefectGlyfStreamOverflow     DefectCode = "glyf.stream_overflow"
	DefectGlyfTransformLength    DefectCode = "glyf.transform_length_mismatch"
	DefectGlyfContourStreamSize  DefectCode = "glyf.contour_stream_size"
	DefectGlyfContourNegative    DefectCode = "glyf.contour_negative"
	DefectGlyfBBoxBitmap         DefectCode = "glyf.bbox_bitmap_size"
	DefectGlyfBBoxData           DefectCode = "glyf.bbox_data_size"
	Defect255UInt16Truncated     DefectCode = "glyf.uint255_truncated"
	Defect255UInt16NonCanonical  DefectCode = "glyf.uint255_noncanonical"
	DefectGlyfPointsCount        DefectCode = "glyf.points_count_mismatch"
	DefectGlyfFlagCount          DefectCode = "glyf.flag_count_mismatch"
	DefectGlyfCompositeTruncated DefectCode = "glyf.composite_truncated"
	DefectGlyfCompositeIndex     DefectCode = "glyf.composite_index_out_of_range"
	DefectGlyfCompositeFlags     DefectCode = "glyf.composite_bad_flags"
	DefectGlyfCompositeStream    DefectCode = "glyf.composite_stream_mismatch"
	DefectGlyfLocaLengthMismatch DefectCode = "glyf.loca_length_mismatch"
)

// Defect describes one fatal invariant violation found during inspection.
type Defect struct {
	Code    DefectCode
	Offset  uint64
	Tag     string
	Message string
}

// String renders a compact, human-readable defect description.
func (d Defect) String() string {
	if d.Tag != "" {
		return fmt.Sprintf("%s at offset %d (table %q): %s", d.Code, d.Offset, d.Tag, d.Message)
	}
	return fmt.Sprintf("%s at offset %d: %s", d.Code, d.Offset, d.Message)
}

// ValidationError aggregates the fatal defects associated with a report.
type ValidationError struct {
	Defects []Defect
}

func (e *ValidationError) Error() string {
	if e == nil || len(e.Defects) == 0 {
		return "inspection failed"
	}
	parts := make([]string, 0, len(e.Defects))
	for _, defect := range e.Defects {
		parts = append(parts, defect.String())
	}
	return strings.Join(parts, "; ")
}

func hasDefect(defects []Defect, code DefectCode) bool {
	for _, defect := range defects {
		if defect.Code == code {
			return true
		}
	}
	return false
}

func validationError(defects []Defect) error {
	if len(defects) == 0 {
		return nil
	}
	copied := make([]Defect, len(defects))
	copy(copied, defects)
	return &ValidationError{Defects: copied}
}

// DecodeError reports why a variable-length integer could not be decoded.
type DecodeError struct {
	Code    DefectCode
	Offset  int
	Message string
}

func (e *DecodeError) Error() string {
	if e == nil {
		return "decode failed"
	}
	return fmt.Sprintf("%s at offset %d: %s", e.Code, e.Offset, e.Message)
}
