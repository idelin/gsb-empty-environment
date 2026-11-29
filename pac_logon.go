package kerberos

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"time"
	"unicode/utf16"
)

const (
	logonInfoFixedSize = 216
	ndrTypeHeaderSize  = 16
)

// SID is a Windows security identifier.  Authority is the 48-bit identifier
// authority and SubAuthorities are stored in wire order.
type SID struct {
	Revision       uint8
	Authority      uint64
	SubAuthorities []uint32
}

// String renders the conventional S-1-... representation.
func (s SID) String() string {
	out := fmt.Sprintf("S-%d-%d", s.Revision, s.Authority)
	for _, sub := range s.SubAuthorities {
		out += fmt.Sprintf("-%d", sub)
	}
	return out
}

// WithRID returns a copy with rid appended as the final sub-authority.
func (s SID) WithRID(rid uint32) SID {
	copySID := s
	copySID.SubAuthorities = append([]uint32(nil), s.SubAuthorities...)
	copySID.SubAuthorities = append(copySID.SubAuthorities, rid)
	return copySID
}

// LogonInfo is the security-relevant portion of an NDR-encoded
// KERB_VALIDATION_INFO in PAC_LOGON_INFO.
type LogonInfo struct {
	Raw                []byte
	LogonTime          time.Time
	EffectiveName      string
	LogonDomainName    string
	UserID             uint32
	PrimaryGroupID     uint32
	GroupIDs           []uint32
	GroupAttributes    []uint32
	GroupSIDs          []SID
	UserFlags          uint32
	UserAccountControl uint32
	DomainSID          *SID
}

// UserSID returns the user's domain-qualified SID when LogonDomainId was
// present in the PAC.
func (l *LogonInfo) UserSID() (SID, bool) {
	if l == nil || l.DomainSID == nil {
		return SID{}, false
	}
	return l.DomainSID.WithRID(l.UserID), true
}

// IsMemberOfRID reports membership in the user, primary-group, or group RID
// list.  RIDs such as 512 (Domain Admins) are relative to the domain SID.
func (l *LogonInfo) IsMemberOfRID(rid uint32) bool {
	if l == nil {
		return false
	}
	if l.UserID == rid || l.PrimaryGroupID == rid {
		return true
	}
	for _, group := range l.GroupIDs {
		if group == rid {
			return true
		}
	}
	return false
}

// ParseLogonInfo parses an NDR KERB_VALIDATION_INFO payload.  It accepts both
// the usual 16-byte NDR type-serialization header and a headerless payload.
func ParseLogonInfo(data []byte) (*LogonInfo, error) {
	var candidates []int
	if len(data) >= ndrTypeHeaderSize && data[0] == 1 && data[1] == 0x10 &&
		binary.LittleEndian.Uint16(data[2:4]) == 8 {
		// Type-serialization v1 with a top-level referent is the real
		// KERB_VALIDATION_INFO layout.  The 16-byte-header form is accepted for
		// interoperability with simplified producers.
		candidates = []int{ndrTypeHeaderSize + 4, ndrTypeHeaderSize}
	} else {
		candidates = []int{0}
	}

	var lastErr error
	for _, base := range candidates {
		if len(data) < base+logonInfoFixedSize {
			continue
		}
		if base == ndrTypeHeaderSize+4 {
			if info, err := parseLogonInfoSequential(data, base); err == nil {
				return info, nil
			} else {
				lastErr = err
			}
			if info, err := parseLogonInfoByOffset(data, base); err == nil {
				return info, nil
			} else {
				lastErr = err
			}
		} else {
			if info, err := parseLogonInfoByOffset(data, base); err == nil {
				return info, nil
			} else {
				lastErr = err
			}
			if info, err := parseLogonInfoSequential(data, base); err == nil {
				return info, nil
			} else {
				lastErr = err
			}
		}
	}
	if lastErr == nil {
		lastErr = fmt.Errorf("LOGON_INFO is shorter than KERB_VALIDATION_INFO")
	}
	return nil, fmt.Errorf("%w: %v", ErrPAC, lastErr)
}

func parseLogonInfoByOffset(data []byte, base int) (*LogonInfo, error) {
	effectiveName, err := parseNDRUnicodeString(data, base+48, base)
	if err != nil {
		return nil, fmt.Errorf("%w: EffectiveName: %v", ErrPAC, err)
	}
	logonDomainName, err := parseNDRUnicodeString(data, base+144, base)
	if err != nil {
		return nil, fmt.Errorf("%w: LogonDomainName: %v", ErrPAC, err)
	}

	groupCount := binary.LittleEndian.Uint32(data[base+108 : base+112])
	groupPtr := binary.LittleEndian.Uint32(data[base+112 : base+116])
	if groupCount > 1_000_000 {
		return nil, fmt.Errorf("%w: unreasonable GroupCount %d", ErrPAC, groupCount)
	}
	if groupCount > 0 && uint64(groupCount)*8 > uint64(len(data)) {
		return nil, fmt.Errorf("%w: GroupCount exceeds LOGON_INFO size", ErrPAC)
	}

	result := &LogonInfo{
		Raw:                bytes.Clone(data),
		LogonTime:          filetimeToTime(binary.LittleEndian.Uint64(data[base : base+8])),
		EffectiveName:      effectiveName,
		LogonDomainName:    logonDomainName,
		UserID:             binary.LittleEndian.Uint32(data[base+100 : base+104]),
		PrimaryGroupID:     binary.LittleEndian.Uint32(data[base+104 : base+108]),
		UserFlags:          binary.LittleEndian.Uint32(data[base+116 : base+120]),
		UserAccountControl: binary.LittleEndian.Uint32(data[base+164 : base+168]),
	}

	if groupPtr != 0 || groupCount != 0 {
		groupOffset, err := ndrReferentOffset(groupPtr, base, base+logonInfoFixedSize, len(data))
		if err != nil {
			return nil, fmt.Errorf("%w: GroupIds pointer: %v", ErrPAC, err)
		}
		groups, attrs, err := parseNDRGroups(data, groupOffset, groupCount)
		if err != nil {
			return nil, err
		}
		result.GroupIDs = groups
		result.GroupAttributes = attrs
	}

	domainPtr := binary.LittleEndian.Uint32(data[base+152 : base+156])
	if domainPtr != 0 {
		domainOffset, err := ndrReferentOffset(domainPtr, base, base+logonInfoFixedSize, len(data))
		if err != nil {
			return nil, fmt.Errorf("%w: LogonDomainId pointer: %v", ErrPAC, err)
		}
		sid, err := parseSID(data[domainOffset:])
		if err != nil {
			return nil, fmt.Errorf("%w: LogonDomainId: %v", ErrPAC, err)
		}
		result.DomainSID = &sid
		for _, rid := range result.GroupIDs {
			result.GroupSIDs = append(result.GroupSIDs, sid.WithRID(rid))
		}
	}
	return result, nil
}

func parseLogonInfoSequential(data []byte, base int) (*LogonInfo, error) {
	if len(data) < base+logonInfoFixedSize {
		return nil, fmt.Errorf("truncated fixed KERB_VALIDATION_INFO")
	}
	cursor := base + logonInfoFixedSize
	var names [6]string
	for i := range names {
		fieldOffset := base + 48 + i*8
		length := int(binary.LittleEndian.Uint16(data[fieldOffset : fieldOffset+2]))
		maxLength := int(binary.LittleEndian.Uint16(data[fieldOffset+2 : fieldOffset+4]))
		pointer := binary.LittleEndian.Uint32(data[fieldOffset+4 : fieldOffset+8])
		if length > maxLength {
			return nil, fmt.Errorf("RPC_UNICODE_STRING Length exceeds MaximumLength")
		}
		if pointer == 0 {
			if length != 0 {
				return nil, fmt.Errorf("null string referent with nonzero Length")
			}
			continue
		}
		value, next, err := consumeNDRUnicodeString(data, cursor, length, maxLength)
		if err != nil {
			return nil, err
		}
		names[i] = value
		cursor = align4(next)
	}

	groupCount := binary.LittleEndian.Uint32(data[base+108 : base+112])
	groupPtr := binary.LittleEndian.Uint32(data[base+112 : base+116])
	var groups, attrs []uint32
	if groupPtr != 0 || groupCount != 0 {
		if groupPtr == 0 {
			return nil, fmt.Errorf("GroupIds is null with nonzero GroupCount")
		}
		if groupCount > 1_000_000 {
			return nil, fmt.Errorf("unreasonable GroupCount %d", groupCount)
		}
		var err error
		groups, attrs, cursor, err = consumeNDRGroups(data, cursor, groupCount)
		if err != nil {
			return nil, err
		}
		cursor = align4(cursor)
	}

	logonServerLength := int(binary.LittleEndian.Uint16(data[base+136 : base+138]))
	logonServerMax := int(binary.LittleEndian.Uint16(data[base+138 : base+140]))
	logonServerPtr := binary.LittleEndian.Uint32(data[base+140 : base+144])
	if logonServerPtr != 0 {
		if _, next, err := consumeNDRUnicodeString(data, cursor, logonServerLength, logonServerMax); err == nil {
			cursor = align4(next)
		} else {
			return nil, err
		}
	}

	domainName, next, err := consumeNDRStringField(data, base+144, cursor)
	if err != nil {
		return nil, fmt.Errorf("LogonDomainName: %v", err)
	}
	cursor = align4(next)

	var domainSID *SID
	domainPtr := binary.LittleEndian.Uint32(data[base+152 : base+156])
	if domainPtr != 0 {
		cursor = align4(cursor)
		sid, err := parseSID(data[cursor:])
		if err != nil {
			return nil, fmt.Errorf("LogonDomainId: %v", err)
		}
		cursor += 8 + 4*len(sid.SubAuthorities)
		domainSID = &sid
	}

	result := &LogonInfo{
		Raw:                bytes.Clone(data),
		LogonTime:          filetimeToTime(binary.LittleEndian.Uint64(data[base : base+8])),
		EffectiveName:      names[0],
		LogonDomainName:    domainName,
		UserID:             binary.LittleEndian.Uint32(data[base+100 : base+104]),
		PrimaryGroupID:     binary.LittleEndian.Uint32(data[base+104 : base+108]),
		GroupIDs:           groups,
		GroupAttributes:    attrs,
		UserFlags:          binary.LittleEndian.Uint32(data[base+116 : base+120]),
		UserAccountControl: binary.LittleEndian.Uint32(data[base+164 : base+168]),
		DomainSID:          domainSID,
	}
	if domainSID != nil {
		for _, rid := range groups {
			result.GroupSIDs = append(result.GroupSIDs, domainSID.WithRID(rid))
		}
	}
	return result, nil
}

func consumeNDRStringField(data []byte, fieldOffset, cursor int) (string, int, error) {
	if fieldOffset+8 > len(data) {
		return "", cursor, fmt.Errorf("RPC_UNICODE_STRING exceeds payload")
	}
	length := int(binary.LittleEndian.Uint16(data[fieldOffset : fieldOffset+2]))
	maxLength := int(binary.LittleEndian.Uint16(data[fieldOffset+2 : fieldOffset+4]))
	pointer := binary.LittleEndian.Uint32(data[fieldOffset+4 : fieldOffset+8])
	if length > maxLength {
		return "", cursor, fmt.Errorf("Length exceeds MaximumLength")
	}
	if pointer == 0 {
		if length != 0 {
			return "", cursor, fmt.Errorf("null string referent with nonzero Length")
		}
		return "", cursor, nil
	}
	return consumeNDRUnicodeString(data, cursor, length, maxLength)
}

func consumeNDRUnicodeString(data []byte, cursor, length, maxLength int) (string, int, error) {
	if length%2 != 0 {
		return "", cursor, fmt.Errorf("odd UTF-16 byte length")
	}
	if cursor < 0 || cursor+12 > len(data) {
		return "", cursor, fmt.Errorf("truncated conformant varying string")
	}
	maxCount := binary.LittleEndian.Uint32(data[cursor : cursor+4])
	offset := binary.LittleEndian.Uint32(data[cursor+4 : cursor+8])
	actualCount := binary.LittleEndian.Uint32(data[cursor+8 : cursor+12])
	if offset != 0 || maxCount < actualCount ||
		uint64(actualCount) != uint64(length/2) ||
		uint64(maxCount) > uint64(maxLength/2) {
		return "", cursor, fmt.Errorf("invalid conformant varying string header")
	}
	start := cursor + 12
	if uint64(length) > uint64(len(data)-start) {
		return "", cursor, fmt.Errorf("string exceeds payload")
	}
	units := make([]uint16, length/2)
	for i := range units {
		units[i] = binary.LittleEndian.Uint16(data[start+i*2 : start+i*2+2])
	}
	value := string(utf16.Decode(units))
	if value != "" {
		if err := validateKerberosString(value); err != nil {
			return "", cursor, err
		}
	}
	return value, start + length, nil
}

func consumeNDRGroups(data []byte, cursor int, count uint32) ([]uint32, []uint32, int, error) {
	if count == 0 {
		return nil, nil, cursor, nil
	}
	if cursor < 0 || cursor+4 > len(data) {
		return nil, nil, cursor, fmt.Errorf("truncated GroupIds conformant array")
	}
	maxCount := binary.LittleEndian.Uint32(data[cursor : cursor+4])
	if maxCount != count {
		return nil, nil, cursor, fmt.Errorf("GroupIds MaxCount %d does not match GroupCount %d", maxCount, count)
	}
	needed := uint64(count) * 8
	start := cursor + 4
	if needed > uint64(len(data)-start) {
		return nil, nil, cursor, fmt.Errorf("GroupIds array exceeds payload")
	}
	groups := make([]uint32, count)
	attrs := make([]uint32, count)
	for i := uint32(0); i < count; i++ {
		pos := start + int(i)*8
		groups[i] = binary.LittleEndian.Uint32(data[pos : pos+4])
		attrs[i] = binary.LittleEndian.Uint32(data[pos+4 : pos+8])
	}
	return groups, attrs, start + int(needed), nil
}

func align4(n int) int {
	return (n + 3) &^ 3
}

func parseNDRUnicodeString(data []byte, fieldOffset, base int) (string, error) {
	if fieldOffset < 0 || fieldOffset+8 > len(data) {
		return "", fmt.Errorf("RPC_UNICODE_STRING exceeds payload")
	}
	length := int(binary.LittleEndian.Uint16(data[fieldOffset : fieldOffset+2]))
	maxLength := int(binary.LittleEndian.Uint16(data[fieldOffset+2 : fieldOffset+4]))
	pointer := binary.LittleEndian.Uint32(data[fieldOffset+4 : fieldOffset+8])
	if length > maxLength {
		return "", fmt.Errorf("Length exceeds MaximumLength")
	}
	if length == 0 {
		return "", nil
	}
	if length%2 != 0 {
		return "", fmt.Errorf("odd UTF-16 byte length")
	}
	if pointer == 0 {
		return "", fmt.Errorf("nonzero Length with null Buffer")
	}
	offset, err := ndrReferentOffset(pointer, base, base+logonInfoFixedSize, len(data))
	if err != nil {
		return "", err
	}
	dataOffset := offset
	// RPC_UNICODE_STRING.Buffer is a conformant varying array of WCHAR in
	// NDR: MaxCount, Offset, ActualCount, then the UTF-16 code units.
	// Some producers emit a simplified referent with the code units directly;
	// accept that layout only when a valid conformant-vary header is absent.
	if offset+12 <= len(data) {
		maxCount := binary.LittleEndian.Uint32(data[offset : offset+4])
		arrayOffset := binary.LittleEndian.Uint32(data[offset+4 : offset+8])
		actualCount := binary.LittleEndian.Uint32(data[offset+8 : offset+12])
		if maxCount >= actualCount && arrayOffset == 0 &&
			uint64(actualCount) == uint64(length/2) &&
			uint64(maxCount) <= uint64(maxLength/2) &&
			uint64(actualCount)*2 <= uint64(len(data)-(offset+12)) {
			dataOffset = offset + 12
		}
	}
	if dataOffset > len(data) || length > len(data)-dataOffset {
		return "", fmt.Errorf("string exceeds payload")
	}
	units := make([]uint16, length/2)
	for i := range units {
		units[i] = binary.LittleEndian.Uint16(data[dataOffset+i*2 : dataOffset+i*2+2])
	}
	value := string(utf16.Decode(units))
	if value != "" {
		if err := validateKerberosString(value); err != nil {
			return "", err
		}
	}
	return value, nil
}

func ndrReferentOffset(pointer uint32, base, minimumRelative, size int) (int, error) {
	if pointer == 0 {
		return 0, fmt.Errorf("null referent")
	}
	absolute := int(pointer)
	if absolute >= minimumRelative && absolute < size {
		return absolute, nil
	}
	relative := base + int(pointer)
	if relative >= minimumRelative && relative < size {
		return relative, nil
	}
	return 0, fmt.Errorf("referent %d is outside payload", pointer)
}

func parseNDRGroups(data []byte, offset int, count uint32) ([]uint32, []uint32, error) {
	if count == 0 {
		return nil, nil, nil
	}
	needed := uint64(count) * 8
	start := offset
	if start < 0 || start+4 > len(data) {
		return nil, nil, fmt.Errorf("%w: GroupIds referent exceeds payload", ErrPAC)
	}
	maxCount := binary.LittleEndian.Uint32(data[start : start+4])
	if uint64(maxCount) == uint64(count) {
		start += 4
	}
	if start > len(data) || needed > uint64(len(data)-start) {
		return nil, nil, fmt.Errorf("%w: GroupIds array exceeds payload", ErrPAC)
	}
	groups := make([]uint32, count)
	attrs := make([]uint32, count)
	for i := uint32(0); i < count; i++ {
		pos := start + int(i)*8
		groups[i] = binary.LittleEndian.Uint32(data[pos : pos+4])
		attrs[i] = binary.LittleEndian.Uint32(data[pos+4 : pos+8])
	}
	return groups, attrs, nil
}

func parseSID(data []byte) (SID, error) {
	if len(data) < 8 {
		return SID{}, fmt.Errorf("truncated SID")
	}
	s := SID{Revision: data[0]}
	if s.Revision != 1 {
		return SID{}, fmt.Errorf("unsupported SID revision %d", s.Revision)
	}
	count := int(data[1])
	if count == 0 || count > 15 {
		return SID{}, fmt.Errorf("invalid SID sub-authority count %d", count)
	}
	needed := 8 + 4*count
	if len(data) < needed {
		return SID{}, fmt.Errorf("truncated SID sub-authorities")
	}
	for i := 0; i < 6; i++ {
		s.Authority = (s.Authority << 8) | uint64(data[2+i])
	}
	s.SubAuthorities = make([]uint32, count)
	for i := 0; i < count; i++ {
		pos := 8 + i*4
		s.SubAuthorities[i] = binary.LittleEndian.Uint32(data[pos : pos+4])
	}
	return s, nil
}
