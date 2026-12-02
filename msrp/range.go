package msrp

import (
	"strconv"
	"strings"
)

// ByteRange is a validated RFC 4975 Byte-Range header value:
//
//	Byte-Range: <start>-<end>/<total>
//
// Byte numbering is 1-based. The special pair start=1,end=0 denotes an empty
// body and has payload length zero. total may be "*" when the total message
// size is unknown.
type ByteRange struct {
	// Start is the first byte offset (1-based).
	Start int64
	// End is the last byte offset (1-based); 0 is only valid with Start==1
	// as the empty-body marker.
	End int64
	// Total is the declared total message size.
	Total int64
	// TotalWild is true when total is "*".
	TotalWild bool
	// Raw is the original header value.
	Raw string
}

// Length returns the number of payload octets this chunk must carry:
// end-start+1 for ordinary ranges, 0 for the 1-0 empty marker.
func (r *ByteRange) Length() int64 {
	if r == nil {
		return 0
	}
	if r.Start == 1 && r.End == 0 {
		return 0
	}
	return r.End - r.Start + 1
}

// EmptyMarker reports whether this is the canonical 1-0 empty-body range.
func (r *ByteRange) EmptyMarker() bool {
	return r != nil && r.Start == 1 && r.End == 0
}

// Overlaps reports whether the two 1-based inclusive intervals intersect.
func (r *ByteRange) Overlaps(other *ByteRange) bool {
	if r == nil || other == nil || r.EmptyMarker() || other.EmptyMarker() {
		return false
	}
	return r.Start <= other.End && other.Start <= r.End
}

// parseDecimalSmall parses a strict non-negative decimal integer.
func parseDecimalSmall(s string) (int64, error) {
	if s == "" {
		return 0, strconv.ErrSyntax
	}
	for i := 0; i < len(s); i++ {
		if s[i] < '0' || s[i] > '9' {
			return 0, strconv.ErrSyntax
		}
	}
	return strconv.ParseInt(s, 10, 64)
}

// ParseByteRange parses and strictly validates a Byte-Range header value.
// All rule violations are returned as *Violation with CodeBadByteRange.
func ParseByteRange(raw string) (*ByteRange, error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return nil, newViolation(CodeBadByteRange, "", "empty Byte-Range header")
	}
	slash := strings.IndexByte(s, '/')
	if slash <= 0 || slash == len(s)-1 {
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range must be 'start-end/total': %q", raw)
	}
	rangePart := s[:slash]
	totalPart := s[slash+1:]

	dash := strings.IndexByte(rangePart, '-')
	if dash <= 0 || dash == len(rangePart)-1 || strings.IndexByte(rangePart[dash+1:], '-') >= 0 {
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range interval must be 'start-end': %q", raw)
	}
	start, err := parseDecimalSmall(rangePart[:dash])
	if err != nil {
		return nil, newViolation(CodeBadByteRange, "", "invalid start in Byte-Range %q: %v", raw, err)
	}
	end, err := parseDecimalSmall(rangePart[dash+1:])
	if err != nil {
		return nil, newViolation(CodeBadByteRange, "", "invalid end in Byte-Range %q: %v", raw, err)
	}
	br := &ByteRange{Start: start, End: end, Raw: s}

	if totalPart == "*" {
		br.TotalWild = true
	} else {
		total, terr := parseDecimalSmall(totalPart)
		if terr != nil {
			return nil, newViolation(CodeBadByteRange, "",
				"Byte-Range total must be a decimal integer or '*': %q", raw)
		}
		br.Total = total
	}

	if start < 1 {
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range start must be >= 1 (byte numbering is 1-based): %q", raw)
	}
	switch {
	case start == 1 && end == 0:
		// Canonical empty-body marker; Length() == 0.
	case end == 0:
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range end=0 is only valid for the empty-body marker start=1: %q", raw)
	case start > end:
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range start (%d) > end (%d): %q", start, end, raw)
	}
	if !br.TotalWild && end > br.Total {
		return nil, newViolation(CodeBadByteRange, "",
			"Byte-Range end (%d) exceeds total (%d): %q", end, br.Total, raw)
	}
	return br, nil
}
