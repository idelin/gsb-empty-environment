package bgpsec

import "encoding/binary"

// ASSegmentType identifies an AS_PATH segment type (RFC 4271 section 5.1.2).
type ASSegmentType uint8

const (
	// ASSet is an unordered AS_SET segment.
	ASSet ASSegmentType = 1
	// ASSequence is an ordered AS_SEQUENCE segment.
	ASSequence ASSegmentType = 2
)

// ASSegment is one AS_PATH / AS4_PATH segment.
type ASSegment struct {
	Type ASSegmentType
	ASNs []uint32
}

// be16/be32 read big-endian integers with an explicit bounds check.
func be16(b []byte) uint16 {
	if len(b) < 2 {
		return 0
	}
	return binary.BigEndian.Uint16(b[:2])
}

func be32(b []byte) uint32 {
	if len(b) < 4 {
		return 0
	}
	return binary.BigEndian.Uint32(b[:4])
}

// parseASPath parses AS_PATH (width 2 or 4) or AS4_PATH (always width 4)
// segment wire data. An empty attribute value is legal for a locally
// originated route and yields no segments.
func parseASPath(buf []byte, width int) ([]ASSegment, error) {
	if width != 2 && width != 4 {
		return nil, ErrBadASPath
	}
	var segments []ASSegment
	pos := 0
	for pos < len(buf) {
		if pos+2 > len(buf) {
			return nil, ErrBadASPath
		}
		segmentType := ASSegmentType(buf[pos])
		if segmentType != ASSet && segmentType != ASSequence {
			return nil, ErrBadASPath
		}
		count := int(buf[pos+1])
		if count == 0 {
			return nil, ErrBadASPath
		}
		pos += 2
		need := count * width
		if pos+need > len(buf) {
			return nil, ErrBadASPath
		}
		segment := ASSegment{Type: segmentType, ASNs: make([]uint32, 0, count)}
		for i := 0; i < count; i++ {
			if width == 4 {
				segment.ASNs = append(segment.ASNs, be32(buf[pos:pos+4]))
				pos += 4
			} else {
				segment.ASNs = append(segment.ASNs, uint32(be16(buf[pos:pos+2])))
				pos += 2
			}
		}
		segments = append(segments, segment)
	}
	return segments, nil
}

// combineASPath reconstructs the effective 4-octet AS path per RFC 6793
// section 5: the leading AS_SEQUENCE of the 2-octet AS_PATH (which carries
// AS_TRANS placeholders) is replaced by the AS4_PATH contents; any trailing
// segments of the 2-octet path are preserved.
func combineASPath(asPath, as4Path []ASSegment) []ASSegment {
	if len(as4Path) == 0 {
		return asPath
	}
	firstSequence := -1
	for i, segment := range asPath {
		if segment.Type == ASSequence {
			firstSequence = i
			break
		}
	}
	if firstSequence < 0 {
		out := make([]ASSegment, 0, len(as4Path)+len(asPath))
		out = append(out, as4Path...)
		out = append(out, asPath...)
		return out
	}
	out := make([]ASSegment, 0, len(as4Path)+len(asPath)-firstSequence)
	out = append(out, as4Path...)
	out = append(out, asPath[firstSequence+1:]...)
	return out
}

// pathContainsAS reports whether the given AS number occurs in any segment.
func pathContainsAS(segments []ASSegment, asn uint32) bool {
	for _, segment := range segments {
		for _, candidate := range segment.ASNs {
			if candidate == asn {
				return true
			}
		}
	}
	return false
}

// originAS extracts the final Origin AS from an AS path. It returns false
// when the path is empty or the final segment is an AS_SET, because an
// AS_SET does not identify a single authoritative origin AS.
func originAS(segments []ASSegment) (uint32, bool) {
	for i := len(segments) - 1; i >= 0; i-- {
		segment := segments[i]
		if len(segment.ASNs) == 0 {
			continue
		}
		if segment.Type == ASSet {
			return 0, false
		}
		return segment.ASNs[len(segment.ASNs)-1], true
	}
	return 0, false
}
