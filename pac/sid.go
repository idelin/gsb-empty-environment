package pac

import (
	"encoding/binary"
	"fmt"
	"strings"
)

// SID is a decoded binary Windows security identifier ([MS-DTYP] 2.4.2).
//
// Wire layout: Revision (1 byte, always 1), SubAuthorityCount (1 byte),
// IdentifierAuthority (6 bytes, big-endian 48-bit), then count little-endian
// uint32 SubAuthority values.
type SID struct {
	Revision     byte
	Authority    [6]byte
	SubAuthority []uint32
	// Raw is the exact original binary SID bytes (8 + 4*count).
	Raw []byte
}

// ParseSID parses a binary Windows SID from b, rejecting truncation, unknown
// revisions and impossible sub-authority counts.
func ParseSID(b []byte) (*SID, error) {
	if len(b) < 8 {
		return nil, fmt.Errorf("%w: need at least 8 header bytes, got %d", ErrSID, len(b))
	}
	revision := b[0]
	count := int(b[1])
	if revision != 1 {
		return nil, fmt.Errorf("%w: unsupported revision %d", ErrSID, revision)
	}
	if count > 15 {
		return nil, fmt.Errorf("%w: SubAuthorityCount %d exceeds maximum 15", ErrSID, count)
	}
	needed := 8 + 4*count
	if len(b) < needed {
		return nil, fmt.Errorf("%w: need %d bytes for %d sub-authorities, got %d",
			ErrSID, needed, count, len(b))
	}

	sid := &SID{
		Revision:     revision,
		SubAuthority: make([]uint32, count),
		Raw:          append([]byte(nil), b[:needed]...),
	}
	copy(sid.Authority[:], b[2:8])
	for i := 0; i < count; i++ {
		sid.SubAuthority[i] = binary.LittleEndian.Uint32(b[8+4*i:])
	}
	return sid, nil
}

// MarshalBinary returns the canonical binary SID encoding.
func (s *SID) MarshalBinary() ([]byte, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil SID", ErrSID)
	}
	count := len(s.SubAuthority)
	if count > 15 {
		return nil, fmt.Errorf("%w: SubAuthorityCount %d exceeds 15", ErrSID, count)
	}
	out := make([]byte, 8+4*count)
	out[0] = s.Revision
	if out[0] == 0 {
		out[0] = 1
	}
	out[1] = byte(count)
	copy(out[2:8], s.Authority[:])
	for i, rid := range s.SubAuthority {
		binary.LittleEndian.PutUint32(out[8+4*i:], rid)
	}
	return out, nil
}

// AuthorityValue returns the 48-bit identifier authority as an integer.
func (s *SID) AuthorityValue() uint64 {
	var value uint64
	for _, octet := range s.Authority {
		value = (value << 8) | uint64(octet)
	}
	return value
}

// String renders the canonical S-1-<authority>-<sub-...> form.
func (s *SID) String() string {
	if s == nil {
		return "<nil-SID>"
	}
	var builder strings.Builder
	fmt.Fprintf(&builder, "S-%d-%d", s.Revision, s.AuthorityValue())
	for _, sub := range s.SubAuthority {
		fmt.Fprintf(&builder, "-%d", sub)
	}
	return builder.String()
}

// RID returns the last sub-authority (the relative identifier). For a domain
// SID such as S-1-5-21-A-B-C the RID is the final domain component C; for a
// principal/group SID S-1-5-21-A-B-C-R it returns R.
func (s *SID) RID() uint32 {
	if s == nil || len(s.SubAuthority) == 0 {
		return 0
	}
	return s.SubAuthority[len(s.SubAuthority)-1]
}

// DomainPrefix returns the SID of the domain/authority that issued this SID:
// all components except the final RID. Examples:
//
//	S-1-5-21-111-222-333-519 -> S-1-5-21-111-222-333
//	S-1-5-32-544             -> S-1-5-32
func (s *SID) DomainPrefix() string {
	if s == nil {
		return ""
	}
	components := s.SubAuthority
	if len(components) > 0 {
		components = components[:len(components)-1]
	}
	var builder strings.Builder
	fmt.Fprintf(&builder, "S-%d-%d", s.Revision, s.AuthorityValue())
	for _, sub := range components {
		fmt.Fprintf(&builder, "-%d", sub)
	}
	return builder.String()
}

// Equal reports whether two SIDs are identical by canonical string.
func (s *SID) Equal(other *SID) bool {
	if s == nil || other == nil {
		return s == other
	}
	return s.String() == other.String()
}

// SIDFromDomainRID appends rid to a domain SID to construct a principal or group
// SID (e.g. domain S-1-5-21-A-B-C + RID 519 -> S-1-5-21-A-B-C-519).
func SIDFromDomainRID(domain *SID, rid uint32) *SID {
	if domain == nil {
		return &SID{Revision: 1, SubAuthority: []uint32{rid}}
	}
	sub := make([]uint32, 0, len(domain.SubAuthority)+1)
	sub = append(sub, domain.SubAuthority...)
	sub = append(sub, rid)
	return &SID{Revision: domain.Revision, Authority: domain.Authority, SubAuthority: sub}
}
