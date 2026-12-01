package pac

import (
	"encoding/binary"
	"fmt"
	"time"
	"unicode/utf16"
)

// filetimeToUnixEpochTicks is the number of 100-nanosecond intervals between
// 1601-01-01T00:00:00Z (Windows FILETIME epoch) and 1970-01-01T00:00:00Z.
const filetimeToUnixEpochTicks uint64 = 116444736000000000

// FiletimeToTime converts a Windows FILETIME (uint64 of 100ns ticks since 1601)
// to a UTC time.
func FiletimeToTime(filetime uint64) time.Time {
	if filetime < filetimeToUnixEpochTicks {
		// Pre-1970 timestamp; interpret as ticks relative to the FILETIME epoch.
		return time.Unix(0, int64(filetime)*100).UTC()
	}
	ticks := int64(filetime) - int64(filetimeToUnixEpochTicks)
	seconds := ticks / 10_000_000
	nanos := (ticks % 10_000_000) * 100
	return time.Unix(seconds, nanos).UTC()
}

// TimeToFiletime converts a time to a Windows FILETIME value.
func TimeToFiletime(t time.Time) uint64 {
	unixTicks := t.Unix()*10_000_000 + int64(t.Nanosecond())/100
	return uint64(unixTicks + int64(filetimeToUnixEpochTicks))
}

// decodeUTF16LE decodes a little-endian UTF-16 byte sequence. Odd trailing
// bytes are ignored; embedded NUL terminators are trimmed.
func decodeUTF16LE(b []byte) string {
	if len(b) >= 2 && len(b)%2 == 1 {
		b = b[:len(b)-1]
	}
	units := make([]uint16, len(b)/2)
	for i := range units {
		units[i] = binary.LittleEndian.Uint16(b[2*i : 2*i+2])
	}
	return string(utf16.Decode(units))
}

// UnicodeString is the PAC flat serialization of RPC_UNICODE_STRING
// ([MS-DTYP] 2.3.11): a 2-byte Length (payload bytes), 2-byte MaximumLength
// and a 4-byte Buffer offset relative to the start of the LOGON_INFO buffer.
type UnicodeString struct {
	Length        uint16
	MaximumLength uint16
	BufferOffset  uint32
	Value         string
}

// GroupMembership is GROUP_MEMBERSHIP ([MS-PAC] 2.5.1): a domain-relative RID
// plus group attributes.
type GroupMembership struct {
	RID        uint32
	Attributes uint32
}

// SIDAndAttributes is KERB_SID_AND_ATTRIBUTES ([MS-PAC] 2.5.3): a full SID
// pointer (resolved during decode) and attributes.
type SIDAndAttributes struct {
	SID        *SID
	Attributes uint32
}

// LogonInfo is the decoded KERB_VALIDATION_INFO carried in buffer type 1.
type LogonInfo struct {
	Raw []byte

	LogonTime          time.Time
	LogoffTime         time.Time
	KickOffTime        time.Time
	PasswordLastSet    time.Time
	PasswordCanChange  time.Time
	PasswordMustChange time.Time

	EffectiveName      UnicodeString
	FullName           UnicodeString
	LogonScript        UnicodeString
	ProfilePath        UnicodeString
	HomeDirectory      UnicodeString
	HomeDirectoryDrive UnicodeString

	LogonCount       uint16
	BadPasswordCount uint16

	UserID         uint32
	PrimaryGroupID uint32
	GroupCount     uint32
	GroupIDs       []GroupMembership
	UserFlags      uint32
	UserSessionKey []byte

	UserLogon       UnicodeString
	LogonServer     UnicodeString
	LogonDomainName UnicodeString
	LogonDomainID   *SID

	UserAccountControl   uint32
	SubAuthStatus        uint32
	LastSuccessfulILogon time.Time
	LastFailedILogon     time.Time
	FailedILogonCount    uint32

	SidCount  uint32
	ExtraSids []SIDAndAttributes

	ResourceGroupDomainSID *SID
	ResourceGroupCount     uint32
	ResourceGroupIDs       []GroupMembership
}

// flatReader is a bounds-checked sequential cursor over the LOGON_INFO blob.
type flatReader struct {
	b   []byte
	pos int
}

func (r *flatReader) need(n int) error {
	if n < 0 || r.pos+n > len(r.b) {
		return fmt.Errorf("%w: offset %d+%d exceeds LOGON_INFO length %d",
			ErrLogonInfo, r.pos, n, len(r.b))
	}
	return nil
}

func (r *flatReader) u16() (uint16, error) {
	if err := r.need(2); err != nil {
		return 0, err
	}
	v := binary.LittleEndian.Uint16(r.b[r.pos:])
	r.pos += 2
	return v, nil
}

func (r *flatReader) u32() (uint32, error) {
	if err := r.need(4); err != nil {
		return 0, err
	}
	v := binary.LittleEndian.Uint32(r.b[r.pos:])
	r.pos += 4
	return v, nil
}

func (r *flatReader) u64() (uint64, error) {
	if err := r.need(8); err != nil {
		return 0, err
	}
	v := binary.LittleEndian.Uint64(r.b[r.pos:])
	r.pos += 8
	return v, nil
}

func (r *flatReader) bytes(n int) ([]byte, error) {
	if err := r.need(n); err != nil {
		return nil, err
	}
	out := append([]byte(nil), r.b[r.pos:r.pos+n]...)
	r.pos += n
	return out, nil
}

// readUnicodeString reads the 8-byte RPC_UNICODE_STRING header and resolves
// the out-of-line UTF-16LE value through its flat offset.
func (r *flatReader) readUnicodeString() (UnicodeString, error) {
	var s UnicodeString
	length, err := r.u16()
	if err != nil {
		return s, err
	}
	maxLength, err := r.u16()
	if err != nil {
		return s, err
	}
	bufferOffset, err := r.u32()
	if err != nil {
		return s, err
	}
	s.Length = length
	s.MaximumLength = maxLength
	s.BufferOffset = bufferOffset

	if length == 0 {
		return s, nil
	}
	start := int(bufferOffset)
	end := start + int(length)
	if start < 0 || end > len(r.b) {
		return s, fmt.Errorf("%w: UnicodeString buffer offset %d length %d out of range (blob %d)",
			ErrLogonInfo, bufferOffset, length, len(r.b))
	}
	s.Value = decodeUTF16LE(r.b[start:end])
	return s, nil
}

// readInlineSID reads a variable-length RPC_SID embedded at the cursor.
func (r *flatReader) readInlineSID() (*SID, error) {
	if err := r.need(8); err != nil {
		return nil, err
	}
	count := int(r.b[r.pos+1])
	needed := 8 + 4*count
	if err := r.need(needed); err != nil {
		return nil, err
	}
	sid, err := ParseSID(r.b[r.pos : r.pos+needed])
	if err != nil {
		return nil, fmt.Errorf("%w: inline SID: %v", ErrLogonInfo, err)
	}
	r.pos += needed
	return sid, nil
}

func readGroupArray(b []byte, offset uint32, count uint32) ([]GroupMembership, error) {
	if count == 0 {
		return []GroupMembership{}, nil
	}
	start := int(offset)
	size := int(count) * 8
	if start < 0 || start+size > len(b) {
		return nil, fmt.Errorf("%w: GroupIds array offset %d count %d out of range (blob %d)",
			ErrLogonInfo, offset, count, len(b))
	}
	groups := make([]GroupMembership, count)
	for i := uint32(0); i < count; i++ {
		p := start + int(i)*8
		groups[i] = GroupMembership{
			RID:        binary.LittleEndian.Uint32(b[p : p+4]),
			Attributes: binary.LittleEndian.Uint32(b[p+4 : p+8]),
		}
	}
	return groups, nil
}

func readSIDAndAttributesArray(b []byte, offset uint32, count uint32) ([]SIDAndAttributes, error) {
	if count == 0 {
		return []SIDAndAttributes{}, nil
	}
	start := int(offset)
	size := int(count) * 8
	if start < 0 || start+size > len(b) {
		return nil, fmt.Errorf("%w: ExtraSids array offset %d count %d out of range (blob %d)",
			ErrLogonInfo, offset, count, len(b))
	}
	entries := make([]SIDAndAttributes, count)
	for i := uint32(0); i < count; i++ {
		p := start + int(i)*8
		sidOffset := binary.LittleEndian.Uint32(b[p : p+4])
		attributes := binary.LittleEndian.Uint32(b[p+4 : p+8])
		sidStart := int(sidOffset)
		if sidStart < 0 || sidStart >= len(b) {
			return nil, fmt.Errorf("%w: ExtraSids[%d] SID offset %d out of range",
				ErrLogonInfo, i, sidOffset)
		}
		sid, err := ParseSID(b[sidStart:])
		if err != nil {
			return nil, fmt.Errorf("%w: ExtraSids[%d]: %v", ErrLogonInfo, i, err)
		}
		entries[i] = SIDAndAttributes{SID: sid, Attributes: attributes}
	}
	return entries, nil
}

// DecodeLogonInfo parses the raw LOGON_INFO buffer (PAC_INFO_BUFFER type 1
// payload) into a LogonInfo. All pointer fields are flat offsets relative to
// the start of this buffer, as used by the PAC serialization.
func DecodeLogonInfo(data []byte) (*LogonInfo, error) {
	r := &flatReader{b: data}
	li := &LogonInfo{Raw: data}

	readTime := func() (time.Time, error) {
		v, err := r.u64()
		if err != nil {
			return time.Time{}, err
		}
		return FiletimeToTime(v), nil
	}

	var err error
	if li.LogonTime, err = readTime(); err != nil {
		return nil, err
	}
	if li.LogoffTime, err = readTime(); err != nil {
		return nil, err
	}
	if li.KickOffTime, err = readTime(); err != nil {
		return nil, err
	}
	if li.PasswordLastSet, err = readTime(); err != nil {
		return nil, err
	}
	if li.PasswordCanChange, err = readTime(); err != nil {
		return nil, err
	}
	if li.PasswordMustChange, err = readTime(); err != nil {
		return nil, err
	}

	if li.EffectiveName, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.FullName, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.LogonScript, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.ProfilePath, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.HomeDirectory, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.HomeDirectoryDrive, err = r.readUnicodeString(); err != nil {
		return nil, err
	}

	if li.LogonCount, err = r.u16(); err != nil {
		return nil, err
	}
	if li.BadPasswordCount, err = r.u16(); err != nil {
		return nil, err
	}
	if li.UserID, err = r.u32(); err != nil {
		return nil, err
	}
	if li.PrimaryGroupID, err = r.u32(); err != nil {
		return nil, err
	}
	if li.GroupCount, err = r.u32(); err != nil {
		return nil, err
	}
	groupIDsOffset, err := r.u32()
	if err != nil {
		return nil, err
	}
	if li.UserFlags, err = r.u32(); err != nil {
		return nil, err
	}
	if li.UserSessionKey, err = r.bytes(16); err != nil {
		return nil, err
	}
	if li.UserLogon, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.LogonServer, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.LogonDomainName, err = r.readUnicodeString(); err != nil {
		return nil, err
	}
	if li.LogonDomainID, err = r.readInlineSID(); err != nil {
		return nil, err
	}
	// Reserved1[2] (two ULONGs, MUST be zero from the KDC).
	if _, err = r.u32(); err != nil {
		return nil, err
	}
	if _, err = r.u32(); err != nil {
		return nil, err
	}
	if li.UserAccountControl, err = r.u32(); err != nil {
		return nil, err
	}
	if li.SubAuthStatus, err = r.u32(); err != nil {
		return nil, err
	}
	if li.LastSuccessfulILogon, err = readTime(); err != nil {
		return nil, err
	}
	if li.LastFailedILogon, err = readTime(); err != nil {
		return nil, err
	}
	if li.FailedILogonCount, err = r.u32(); err != nil {
		return nil, err
	}
	if _, err = r.u32(); err != nil { // Reserved3
		return nil, err
	}
	if li.SidCount, err = r.u32(); err != nil {
		return nil, err
	}
	extraSidsOffset, err := r.u32()
	if err != nil {
		return nil, err
	}
	if li.ResourceGroupDomainSID, err = r.readInlineSID(); err != nil {
		return nil, err
	}
	if li.ResourceGroupCount, err = r.u32(); err != nil {
		return nil, err
	}
	resourceGroupIDsOffset, err := r.u32()
	if err != nil {
		return nil, err
	}

	if li.GroupIDs, err = readGroupArray(data, groupIDsOffset, li.GroupCount); err != nil {
		return nil, err
	}
	if li.ExtraSids, err = readSIDAndAttributesArray(data, extraSidsOffset, li.SidCount); err != nil {
		return nil, err
	}
	if li.ResourceGroupIDs, err = readGroupArray(data, resourceGroupIDsOffset, li.ResourceGroupCount); err != nil {
		return nil, err
	}
	return li, nil
}
