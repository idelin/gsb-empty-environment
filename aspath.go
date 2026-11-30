package bgp

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net/netip"
)

// ASSegmentType is the one-octet AS path segment type.
type ASSegmentType uint8

const (
	// ASSet is an unordered set of AS numbers; it counts as one hop.
	ASSet ASSegmentType = 1
	// ASSequence is an ordered sequence of AS numbers.
	ASSequence ASSegmentType = 2
	// ASConfedSequence is an ordered confederation sequence; it counts as zero hops.
	ASConfedSequence ASSegmentType = 3
	// ASConfedSet is a confederation set; it counts as zero hops.
	ASConfedSet ASSegmentType = 4
)

// ErrASLoop indicates that the local AS number occurs in the effective path.
var ErrASLoop = errors.New("bgp: local AS present in AS path")

// ASSegment is one segment of an AS path.
type ASSegment struct {
	Type ASSegmentType
	ASNs []uint32
}

// ASPath is an ordered list of AS path segments, from the nearest to the
// farthest AS.
type ASPath []ASSegment

// Clone returns a deep copy of the path.
func (p ASPath) Clone() ASPath {
	out := make(ASPath, len(p))
	for i, segment := range p {
		out[i] = ASSegment{Type: segment.Type, ASNs: append([]uint32(nil), segment.ASNs...)}
	}
	return out
}

// Length returns the BGP AS-path length. An AS_SET counts as one, an
// AS_SEQUENCE counts once per AS, and confederation segments count as zero.
func (p ASPath) Length() int {
	length := 0
	for _, segment := range p {
		switch segment.Type {
		case ASSequence:
			length += len(segment.ASNs)
		case ASSet:
			length++
		}
	}
	return length
}

// Count is an alias for Length.
func (p ASPath) Count() int { return p.Length() }

// ASNumbers flattens all AS numbers in path order.
func (p ASPath) ASNumbers() []uint32 {
	var out []uint32
	for _, segment := range p {
		out = append(out, segment.ASNs...)
	}
	return out
}

// Contains reports whether asn occurs anywhere in the path.
func (p ASPath) Contains(asn uint32) bool {
	for _, segment := range p {
		for _, candidate := range segment.ASNs {
			if candidate == asn {
				return true
			}
		}
	}
	return false
}

// FirstAS returns the first AS in the nearest non-confederation segment. For
// an AS_SET, which is unordered, the numerically smallest AS is returned so
// that the result is deterministic.
func (p ASPath) FirstAS() (uint32, bool) {
	for _, segment := range p {
		if segment.Type == ASConfedSequence || segment.Type == ASConfedSet {
			continue
		}
		if len(segment.ASNs) == 0 {
			continue
		}
		first := segment.ASNs[0]
		if segment.Type == ASSet {
			for _, asn := range segment.ASNs[1:] {
				if asn < first {
					first = asn
				}
			}
		}
		return first, true
	}
	return 0, false
}

// Equal reports whether two paths have identical segment structure and AS
// numbers.
func (p ASPath) Equal(other ASPath) bool {
	if len(p) != len(other) {
		return false
	}
	for i := range p {
		if p[i].Type != other[i].Type || len(p[i].ASNs) != len(other[i].ASNs) {
			return false
		}
		for j := range p[i].ASNs {
			if p[i].ASNs[j] != other[i].ASNs[j] {
				return false
			}
		}
	}
	return true
}

// ParseASPath decodes an AS_PATH payload. fourOctet selects 4-octet AS numbers
// (AS4_PATH) instead of the normal 2-octet AS_PATH encoding.
func ParseASPath(data []byte, fourOctet bool) (ASPath, error) {
	width := 2
	if fourOctet {
		width = 4
	}
	var path ASPath
	for offset := 0; offset < len(data); {
		if len(data)-offset < 2 {
			return nil, fmt.Errorf("%w: truncated AS path segment header", ErrMalformedAttribute)
		}
		segmentType := ASSegmentType(data[offset])
		count := int(data[offset+1])
		offset += 2
		if segmentType < ASSet || segmentType > ASConfedSet {
			return nil, fmt.Errorf("%w: unknown AS path segment type %d", ErrMalformedAttribute, segmentType)
		}
		if count == 0 {
			return nil, fmt.Errorf("%w: zero-length AS path segment", ErrMalformedAttribute)
		}
		need := count * width
		if need > len(data)-offset {
			return nil, fmt.Errorf("%w: AS path segment needs %d bytes, only %d remain", ErrMalformedAttribute, need, len(data)-offset)
		}
		segment := ASSegment{Type: segmentType, ASNs: make([]uint32, count)}
		for i := 0; i < count; i++ {
			if fourOctet {
				segment.ASNs[i] = binary.BigEndian.Uint32(data[offset : offset+4])
				offset += 4
			} else {
				segment.ASNs[i] = uint32(binary.BigEndian.Uint16(data[offset : offset+2]))
				offset += 2
			}
		}
		path = append(path, segment)
	}
	return path, nil
}

// ParseAS4Path decodes an AS4_PATH payload. RFC 6793 forbids confederation
// segments in AS4_PATH, and requires receivers to discard them while
// continuing to process the UPDATE.
func ParseAS4Path(data []byte) (ASPath, error) {
	path, err := ParseASPath(data, true)
	if err != nil {
		return nil, err
	}
	filtered := make(ASPath, 0, len(path))
	for _, segment := range path {
		if segment.Type == ASConfedSequence || segment.Type == ASConfedSet {
			continue
		}
		filtered = append(filtered, segment)
	}
	return filtered, nil
}

// ParseAS4PathStrict decodes an AS4_PATH payload and rejects confederation
// segments. ParseAS4Path follows the RFC 6793 receive-side rule instead.
func ParseAS4PathStrict(data []byte) (ASPath, error) {
	path, err := ParseASPath(data, true)
	if err != nil {
		return nil, err
	}
	for _, segment := range path {
		if segment.Type == ASConfedSequence || segment.Type == ASConfedSet {
			return nil, fmt.Errorf("%w: confederation segment in AS4_PATH", ErrMalformedAttribute)
		}
	}
	return path, nil
}

// EncodeASPath encodes a path using 2-octet AS numbers, or 4-octet AS numbers
// when fourOctet is true. In 2-octet mode, AS numbers above 65535 are encoded
// as AS_TRANS as required by RFC 6793.
func EncodeASPath(path ASPath, fourOctet bool) ([]byte, error) {
	var out []byte
	for i, segment := range path {
		if segment.Type < ASSet || segment.Type > ASConfedSet {
			return nil, fmt.Errorf("%w: segment %d has invalid type %d", ErrMalformedAttribute, i, segment.Type)
		}
		if len(segment.ASNs) == 0 || len(segment.ASNs) > 0xff {
			return nil, fmt.Errorf("%w: segment %d has invalid length %d", ErrMalformedAttribute, i, len(segment.ASNs))
		}
		out = append(out, byte(segment.Type), byte(len(segment.ASNs)))
		for _, asn := range segment.ASNs {
			if fourOctet {
				var encoded [4]byte
				binary.BigEndian.PutUint32(encoded[:], asn)
				out = append(out, encoded[:]...)
				continue
			}
			if asn > 0xffff {
				asn = AS_TRANS
			}
			var encoded [2]byte
			binary.BigEndian.PutUint16(encoded[:], uint16(asn))
			out = append(out, encoded[:]...)
		}
	}
	if len(out) > 0xffff {
		return nil, fmt.Errorf("%w: encoded AS path exceeds 65535 bytes", ErrMalformedAttribute)
	}
	return out, nil
}

// Encode encodes an AS path. See EncodeASPath.
func (p ASPath) Encode(fourOctet bool) ([]byte, error) {
	return EncodeASPath(p, fourOctet)
}

// MergeAS4Path implements the RFC 6793 section 4.2.3 merge. The second return
// value reports whether AS4_PATH was actually used. When AS_PATH has fewer AS
// numbers than AS4_PATH, AS4_PATH is ignored.
func MergeAS4Path(asPath, as4Path ASPath) (ASPath, bool) {
	asCount := asPath.Length()
	as4Count := as4Path.Length()
	if as4Count == 0 || asCount < as4Count {
		return asPath.Clone(), false
	}

	keep := asCount - as4Count
	included := make([]bool, len(asPath))
	pieces := make([]ASSegment, len(asPath))
	for i, segment := range asPath {
		if segment.Type == ASConfedSequence || segment.Type == ASConfedSet || keep == 0 {
			continue
		}
		switch segment.Type {
		case ASSequence:
			take := len(segment.ASNs)
			if take > keep {
				take = keep
			}
			if take > 0 {
				included[i] = true
				pieces[i] = ASSegment{
					Type: ASSequence,
					ASNs: append([]uint32(nil), segment.ASNs[:take]...),
				}
				keep -= take
			}
		case ASSet:
			included[i] = true
			pieces[i] = cloneASSegment(segment)
			keep--
		}
	}

	// RFC 6793 includes a confederation segment if it is the leading segment
	// or adjacent to a segment taken from the leading AS_PATH information.
	for i, segment := range asPath {
		if segment.Type != ASConfedSequence && segment.Type != ASConfedSet {
			continue
		}
		if i == 0 || included[i-1] {
			included[i] = true
			pieces[i] = cloneASSegment(segment)
		}
	}

	merged := make(ASPath, 0, len(asPath)+len(as4Path))
	for i := range asPath {
		if included[i] {
			merged = appendASSegment(merged, pieces[i])
		}
	}
	for _, segment := range as4Path {
		merged = appendASSegment(merged, segment)
	}
	return merged, true
}

// MergeAS4 is an alias for MergeAS4Path.
func MergeAS4(asPath, as4Path ASPath) (ASPath, bool) {
	return MergeAS4Path(asPath, as4Path)
}

// Aggregator is the decoded AGGREGATOR or AS4_AGGREGATOR value.
type Aggregator struct {
	ASN     uint32
	Address netip.Addr
}

// ParseAggregator decodes a 6-octet AGGREGATOR or 8-octet AS4_AGGREGATOR.
func ParseAggregator(value []byte, fourOctet bool) (Aggregator, error) {
	want := 6
	if fourOctet {
		want = 8
	}
	if len(value) != want {
		return Aggregator{}, fmt.Errorf("%w: expected %d-byte aggregator, got %d", ErrMalformedAttribute, want, len(value))
	}
	var asn uint32
	addressOffset := 2
	if fourOctet {
		asn = binary.BigEndian.Uint32(value[:4])
		addressOffset = 4
	} else {
		asn = uint32(binary.BigEndian.Uint16(value[:2]))
	}
	var raw [4]byte
	copy(raw[:], value[addressOffset:])
	return Aggregator{ASN: asn, Address: netip.AddrFrom4(raw)}, nil
}

// Encode serializes the aggregator. In 2-octet mode, AS numbers above 65535
// are represented as AS_TRANS.
func (a Aggregator) Encode(fourOctet bool) ([]byte, error) {
	if !a.Address.IsValid() {
		return nil, fmt.Errorf("%w: invalid aggregator address", ErrMalformedAttribute)
	}
	addr := a.Address
	if addr.Is4In6() {
		addr = addr.Unmap()
	}
	if !addr.Is4() {
		return nil, fmt.Errorf("%w: aggregator address must be IPv4", ErrMalformedAttribute)
	}
	raw := addr.As4()
	if fourOctet {
		out := make([]byte, 8)
		binary.BigEndian.PutUint32(out[:4], a.ASN)
		copy(out[4:], raw[:])
		return out, nil
	}
	out := make([]byte, 6)
	asn := a.ASN
	if asn > 0xffff {
		asn = AS_TRANS
	}
	binary.BigEndian.PutUint16(out[:2], uint16(asn))
	copy(out[2:], raw[:])
	return out, nil
}

// Attributes is the parsed form of the path attributes used by the routing
// engine. Presence bits distinguish an absent attribute from a zero value.
type Attributes struct {
	Origin          uint8
	HasOrigin       bool
	ASPath          ASPath
	HasASPath       bool
	NextHop         netip.Addr
	HasNextHop      bool
	MED             uint32
	HasMED          bool
	LocalPref       uint32
	HasLocalPref    bool
	AtomicAggregate bool

	Aggregator      *Aggregator
	AS4Path         ASPath
	HasAS4Path      bool
	AS4Aggregator   *Aggregator
	ClusterList     []netip.Addr
	OriginatorID    netip.Addr
	HasOriginatorID bool
	Raw             []PathAttribute
}

// PathAttributes is an alias for Attributes.
type PathAttributes = Attributes

// ParseAttributes validates and decodes the known attributes in attrs.
func ParseAttributes(attrs []PathAttribute) (*Attributes, error) {
	out := &Attributes{Raw: append([]PathAttribute(nil), attrs...)}
	seen := make(map[uint8]struct{}, len(attrs))
	for i, attr := range attrs {
		if _, duplicate := seen[attr.TypeCode]; duplicate {
			return nil, fmt.Errorf("%w: duplicate type %d at index %d", ErrMalformedAttribute, attr.TypeCode, i)
		}
		seen[attr.TypeCode] = struct{}{}

		switch attr.TypeCode {
		case AttrOrigin:
			if len(attr.Value) != 1 {
				return nil, fmt.Errorf("%w: ORIGIN length %d", ErrMalformedAttribute, len(attr.Value))
			}
			if attr.Value[0] > 2 {
				return nil, fmt.Errorf("%w: invalid ORIGIN value %d", ErrMalformedAttribute, attr.Value[0])
			}
			out.Origin, out.HasOrigin = attr.Value[0], true
		case AttrASPath:
			path, err := ParseASPath(attr.Value, false)
			if err != nil {
				return nil, fmt.Errorf("AS_PATH: %w", err)
			}
			out.ASPath, out.HasASPath = path, true
		case AttrNextHop:
			if len(attr.Value) != 4 {
				return nil, fmt.Errorf("%w: NEXT_HOP length %d", ErrMalformedAttribute, len(attr.Value))
			}
			var raw [4]byte
			copy(raw[:], attr.Value)
			out.NextHop, out.HasNextHop = netip.AddrFrom4(raw), true
		case AttrMED:
			if len(attr.Value) != 4 {
				return nil, fmt.Errorf("%w: MED length %d", ErrMalformedAttribute, len(attr.Value))
			}
			out.MED, out.HasMED = binary.BigEndian.Uint32(attr.Value), true
		case AttrLocalPref:
			if len(attr.Value) != 4 {
				return nil, fmt.Errorf("%w: LOCAL_PREF length %d", ErrMalformedAttribute, len(attr.Value))
			}
			out.LocalPref, out.HasLocalPref = binary.BigEndian.Uint32(attr.Value), true
		case AttrAtomicAggregate:
			if len(attr.Value) != 0 {
				return nil, fmt.Errorf("%w: ATOMIC_AGGREGATE length %d", ErrMalformedAttribute, len(attr.Value))
			}
			out.AtomicAggregate = true
		case AttrAggregator:
			aggregator, err := ParseAggregator(attr.Value, false)
			if err != nil {
				return nil, fmt.Errorf("AGGREGATOR: %w", err)
			}
			out.Aggregator = &aggregator
		case AttrAS4Path:
			path, err := ParseAS4Path(attr.Value)
			if err != nil {
				return nil, fmt.Errorf("AS4_PATH: %w", err)
			}
			out.AS4Path, out.HasAS4Path = path, true
		case AttrAS4Aggregator:
			aggregator, err := ParseAggregator(attr.Value, true)
			if err != nil {
				return nil, fmt.Errorf("AS4_AGGREGATOR: %w", err)
			}
			out.AS4Aggregator = &aggregator
		case AttrOriginatorID:
			if len(attr.Value) != 4 {
				return nil, fmt.Errorf("%w: ORIGINATOR_ID length %d", ErrMalformedAttribute, len(attr.Value))
			}
			var raw [4]byte
			copy(raw[:], attr.Value)
			out.OriginatorID, out.HasOriginatorID = netip.AddrFrom4(raw), true
		case AttrClusterList:
			if len(attr.Value)%4 != 0 {
				return nil, fmt.Errorf("%w: CLUSTER_LIST length %d", ErrMalformedAttribute, len(attr.Value))
			}
			out.ClusterList = make([]netip.Addr, 0, len(attr.Value)/4)
			for offset := 0; offset < len(attr.Value); offset += 4 {
				var raw [4]byte
				copy(raw[:], attr.Value[offset:offset+4])
				out.ClusterList = append(out.ClusterList, netip.AddrFrom4(raw))
			}
		}
	}
	return out, nil
}

// MergeAS4 performs the RFC 6793 effective-path reconstruction: it merges
// AS4_PATH, applies AGGREGATOR/AS4_AGGREGATOR replacement rules, and rejects
// a path containing localAS.
func (a *Attributes) MergeAS4(localAS uint32) error {
	if a == nil {
		return fmt.Errorf("%w: nil attributes", ErrMalformedAttribute)
	}
	if a.HasAS4Path {
		if a.HasASPath {
			merged, _ := MergeAS4Path(a.ASPath, a.AS4Path)
			a.ASPath = merged
		}
		a.AS4Path = nil
		a.HasAS4Path = false
	}

	if localAS != 0 && a.HasASPath && a.ASPath.Contains(localAS) {
		return fmt.Errorf("%w: AS%d", ErrASLoop, localAS)
	}

	switch {
	case a.Aggregator == nil:
		a.AS4Aggregator = nil
	case a.Aggregator.ASN != AS_TRANS:
		a.AS4Aggregator = nil
	case a.AS4Aggregator != nil:
		replacement := *a.AS4Aggregator
		a.Aggregator = &replacement
		a.AS4Aggregator = nil
	}
	return nil
}

// MergeAS4Attributes parses attrs and applies Attributes.MergeAS4.
func MergeAS4Attributes(attrs []PathAttribute, localAS uint32) (*Attributes, error) {
	parsed, err := ParseAttributes(attrs)
	if err != nil {
		return nil, err
	}
	if err := parsed.MergeAS4(localAS); err != nil {
		return nil, err
	}
	return parsed, nil
}

func cloneASSegment(segment ASSegment) ASSegment {
	return ASSegment{Type: segment.Type, ASNs: append([]uint32(nil), segment.ASNs...)}
}

func appendASSegment(path ASPath, segment ASSegment) ASPath {
	if segment.Type == ASSequence && len(path) > 0 && path[len(path)-1].Type == ASSequence {
		path[len(path)-1].ASNs = append(path[len(path)-1].ASNs, segment.ASNs...)
		return path
	}
	return append(path, cloneASSegment(segment))
}
