package ospfv3

import (
	"encoding/binary"
	"errors"
	"fmt"
	"math"
	"net/netip"
)

// lsaHeaderLen is the size of an OSPFv3 LSA header.
const lsaHeaderLen = 20

var (
	// ErrMalformedLSA is returned when raw LSA bytes cannot be decoded.
	ErrMalformedLSA = errors.New("ospfv3: malformed LSA")
	// ErrInvalidLength is returned when an LSA length is inconsistent with
	// its body.
	ErrInvalidLength = errors.New("ospfv3: invalid LSA length")
	// ErrReservedSequence is returned when the reserved sequence number
	// 0x80000000 is encountered.
	ErrReservedSequence = errors.New("ospfv3: reserved LSA sequence number")
	// ErrWrongLSAType is returned when a typed body is requested from an LSA
	// of another type.
	ErrWrongLSAType = errors.New("ospfv3: wrong LSA type")
	// ErrInvalidPrefix is returned for a prefix that is not a valid IPv6
	// prefix.
	ErrInvalidPrefix = errors.New("ospfv3: invalid IPv6 prefix")
	// ErrNilLSA is returned when a nil LSA is passed to an API.
	ErrNilLSA = errors.New("ospfv3: nil LSA")
)

// RouterID is an OSPF Router ID in host byte order.
type RouterID uint32

// String formats the Router ID in dotted-quad notation.
func (r RouterID) String() string {
	return netip.AddrFrom4([4]byte{
		byte(r >> 24), byte(r >> 16), byte(r >> 8), byte(r),
	}).String()
}

// LSAKey uniquely identifies an LSA instance within an area LSDB.
type LSAKey struct {
	Type              uint16
	LinkStateID       uint32
	AdvertisingRouter RouterID
}

func (k LSAKey) String() string {
	return fmt.Sprintf("type=0x%04x id=%d adv=%s", k.Type, k.LinkStateID, k.AdvertisingRouter)
}

// Header is the 20-byte header common to every OSPFv3 LSA.
type Header struct {
	Age               uint16
	Type              uint16
	LinkStateID       uint32
	AdvertisingRouter RouterID
	SequenceNumber    uint32
	Checksum          uint16
	Length            uint16
}

// LSA is an OSPFv3 Link State Advertisement.  Body contains the type-specific
// payload following the 20-byte header.
type LSA struct {
	Header
	Body []byte
}

// Key returns the LSDB key of the LSA.
func (l *LSA) Key() LSAKey {
	return LSAKey{
		Type:              l.Type,
		LinkStateID:       l.LinkStateID,
		AdvertisingRouter: l.AdvertisingRouter,
	}
}

// Clone returns a deep copy of the LSA.
func (l *LSA) Clone() *LSA {
	if l == nil {
		return nil
	}
	clone := *l
	clone.Body = append([]byte(nil), l.Body...)
	return &clone
}

// Validate checks the LSA header and, for the three intra-area LSA types,
// the structure of the body.  It does not verify the Fletcher checksum;
// use ChecksumValid for that.
func (l *LSA) Validate() error {
	if l == nil {
		return ErrNilLSA
	}
	if l.Type == 0 {
		return fmt.Errorf("%w: zero LS type", ErrMalformedLSA)
	}
	if l.SequenceNumber == ReservedSequenceNumber {
		return ErrReservedSequence
	}
	if len(l.Body) > math.MaxUint16-lsaHeaderLen {
		return fmt.Errorf("%w: body is %d bytes", ErrInvalidLength, len(l.Body))
	}
	if l.Length != 0 && int(l.Length) != lsaHeaderLen+len(l.Body) {
		return fmt.Errorf("%w: header length %d, body %d", ErrInvalidLength, l.Length, len(l.Body))
	}
	switch l.Type {
	case LSATypeRouter:
		if _, err := ParseRouterBody(l.Body); err != nil {
			return err
		}
	case LSATypeNetwork:
		if _, err := ParseNetworkBody(l.Body); err != nil {
			return err
		}
	case LSATypeIntraAreaPrefix:
		if _, err := ParseIntraAreaPrefixBody(l.Body); err != nil {
			return err
		}
	}
	return nil
}

// ParseLSAHeader decodes the 20-byte header of an OSPFv3 LSA.  Only the
// header needs to be present; the Length field is validated but the body is
// not required.
func ParseLSAHeader(raw []byte) (Header, error) {
	if len(raw) < lsaHeaderLen {
		return Header{}, fmt.Errorf("%w: %d bytes, need at least %d", ErrMalformedLSA, len(raw), lsaHeaderLen)
	}
	length := binary.BigEndian.Uint16(raw[18:20])
	if length < lsaHeaderLen {
		return Header{}, fmt.Errorf("%w: length field %d", ErrInvalidLength, length)
	}
	h := Header{
		Age:               binary.BigEndian.Uint16(raw[0:2]),
		Type:              binary.BigEndian.Uint16(raw[2:4]),
		LinkStateID:       binary.BigEndian.Uint32(raw[4:8]),
		AdvertisingRouter: RouterID(binary.BigEndian.Uint32(raw[8:12])),
		SequenceNumber:    binary.BigEndian.Uint32(raw[12:16]),
		Checksum:          binary.BigEndian.Uint16(raw[16:18]),
		Length:            length,
	}
	if h.Type == 0 {
		return Header{}, fmt.Errorf("%w: zero LS type", ErrMalformedLSA)
	}
	if h.SequenceNumber == ReservedSequenceNumber {
		return Header{}, ErrReservedSequence
	}
	return h, nil
}

// ParseLSA decodes a complete OSPFv3 LSA.  Additional bytes after the length
// carried in the header are ignored.  The checksum is decoded but not
// verified; use ChecksumValid when checksum validation is required.
func ParseLSA(raw []byte) (*LSA, error) {
	h, err := ParseLSAHeader(raw)
	if err != nil {
		return nil, err
	}
	length := h.Length
	if int(length) > len(raw) {
		return nil, fmt.Errorf("%w: length field %d exceeds buffer %d", ErrInvalidLength, length, len(raw))
	}
	l := &LSA{
		Header: h,
		Body:   append([]byte(nil), raw[lsaHeaderLen:length]...),
	}
	if err := l.Validate(); err != nil {
		return nil, err
	}
	return l, nil
}

// Marshal encodes the LSA, refreshing its Length and Checksum fields.
func (l *LSA) Marshal() ([]byte, error) {
	if err := l.Validate(); err != nil {
		return nil, err
	}
	if l.Age > MaxAge {
		l.Age = MaxAge
	}
	l.Length = uint16(lsaHeaderLen + len(l.Body))
	raw := make([]byte, int(l.Length))
	binary.BigEndian.PutUint16(raw[0:2], l.Age)
	binary.BigEndian.PutUint16(raw[2:4], l.Type)
	binary.BigEndian.PutUint32(raw[4:8], l.LinkStateID)
	binary.BigEndian.PutUint32(raw[8:12], uint32(l.AdvertisingRouter))
	binary.BigEndian.PutUint32(raw[12:16], l.SequenceNumber)
	// bytes 16:18 are the checksum and are left zero while it is computed
	binary.BigEndian.PutUint16(raw[18:20], l.Length)
	copy(raw[lsaHeaderLen:], l.Body)
	l.Checksum = fletcherChecksum(raw)
	binary.BigEndian.PutUint16(raw[16:18], l.Checksum)
	return raw, nil
}

// ChecksumValid reports whether the LSA's Checksum field is the Fletcher
// checksum of its current header and body.
func (l *LSA) ChecksumValid() bool {
	if l == nil {
		return false
	}
	raw, err := l.marshalWithChecksum(0)
	if err != nil {
		return false
	}
	return fletcherChecksum(raw) == l.Checksum
}

// ComputeChecksum computes the Fletcher checksum for the LSA's current header and
// body, ignoring the value already stored in Checksum.
func (l *LSA) ComputeChecksum() (uint16, error) {
	if l == nil {
		return 0, ErrNilLSA
	}
	raw, err := l.marshalWithChecksum(0)
	if err != nil {
		return 0, err
	}
	return fletcherChecksum(raw), nil
}

func (l *LSA) marshalWithChecksum(checksum uint16) ([]byte, error) {
	if len(l.Body) > math.MaxUint16-lsaHeaderLen {
		return nil, ErrInvalidLength
	}
	length := uint16(lsaHeaderLen + len(l.Body))
	raw := make([]byte, int(length))
	binary.BigEndian.PutUint16(raw[0:2], l.Age)
	binary.BigEndian.PutUint16(raw[2:4], l.Type)
	binary.BigEndian.PutUint32(raw[4:8], l.LinkStateID)
	binary.BigEndian.PutUint32(raw[8:12], uint32(l.AdvertisingRouter))
	binary.BigEndian.PutUint32(raw[12:16], l.SequenceNumber)
	binary.BigEndian.PutUint16(raw[16:18], checksum)
	binary.BigEndian.PutUint16(raw[18:20], length)
	copy(raw[lsaHeaderLen:], l.Body)
	return raw, nil
}

// FletcherChecksum returns the OSPF Fletcher checksum of a complete LSA.  The
// LS Age field and any value already present in the checksum field are
// excluded from the computation.  It returns zero if buf is shorter than an
// LSA header.
func FletcherChecksum(buf []byte) uint16 {
	if len(buf) < lsaHeaderLen {
		return 0
	}
	length := binary.BigEndian.Uint16(buf[18:20])
	if length < lsaHeaderLen || int(length) > len(buf) {
		return 0
	}
	return fletcherChecksum(buf[:length])
}

// VerifyFletcherChecksum verifies the checksum field of a complete LSA.
func VerifyFletcherChecksum(buf []byte) bool {
	if len(buf) < lsaHeaderLen {
		return false
	}
	length := binary.BigEndian.Uint16(buf[18:20])
	if length < lsaHeaderLen || int(length) > len(buf) {
		return false
	}
	return FletcherChecksum(buf) == binary.BigEndian.Uint16(buf[16:18])
}

// fletcherChecksum computes the Fletcher checksum over buf[2:] with the
// checksum field at buf[16:18] treated as zero.  For a byte string of length
// n with the checksum at offset p, requiring both Fletcher residues to be
// zero gives:
//
//	A = (n-p-1)*c0 - c1  (mod 255)
//	B = -c0 - A          (mod 255)
func fletcherChecksum(buf []byte) uint16 {
	var c0, c1 uint32
	for i := 2; i < len(buf); i++ {
		b := buf[i]
		if i == 16 || i == 17 {
			b = 0
		}
		c0 = (c0 + uint32(b)) % 255
		c1 = (c1 + c0) % 255
	}
	const p = 14 // offset of checksum field relative to buf[2:]
	n := len(buf) - 2
	a := (int64(n-p-1)*int64(c0) - int64(c1)) % 255
	if a <= 0 {
		a += 255
	}
	b := (255 - (int64(c0)+a)%255) % 255
	if b == 0 {
		b = 255
	}
	return uint16(a)<<8 | uint16(b)
}

// compareSequence compares two LSA sequence numbers as signed 32-bit values.
// The result is positive when a is more recent than b.
func compareSequence(a, b uint32) int {
	ai, bi := int64(int32(a)), int64(int32(b))
	switch {
	case ai > bi:
		return 1
	case ai < bi:
		return -1
	default:
		return 0
	}
}

// CompareSequence compares two LSA sequence numbers using RFC 2328 signed
// 32-bit ordering.  It returns a positive value when a is newer, zero when
// they are equal, and a negative value when b is newer.
func CompareSequence(a, b uint32) int {
	return compareSequence(a, b)
}

// IsValidSequence reports whether seq is a legal LSA sequence number.
// 0x80000000 is reserved and must never be used.
func IsValidSequence(seq uint32) bool {
	return seq != ReservedSequenceNumber
}

// CompareLSA compares two LSA instances in the order mandated by RFC 2328
// section 13.1: sequence number, then checksum, then age.  It returns a
// positive value when a is more recent than b, zero when the instances are
// considered the same, and a negative value when b is more recent.
func CompareLSA(a, b *LSA) int {
	switch {
	case a == nil && b == nil:
		return 0
	case a == nil:
		return -1
	case b == nil:
		return 1
	}
	if c := compareSequence(a.SequenceNumber, b.SequenceNumber); c != 0 {
		return c
	}
	switch {
	case a.Checksum > b.Checksum:
		return 1
	case a.Checksum < b.Checksum:
		return -1
	}
	aMax := a.Age >= MaxAge
	bMax := b.Age >= MaxAge
	switch {
	case aMax && bMax:
		return 0
	case aMax:
		return 1
	case bMax:
		return -1
	}
	diff := int(a.Age) - int(b.Age)
	switch {
	case diff > MaxAgeDiff:
		return -1
	case diff < -MaxAgeDiff:
		return 1
	default:
		return 0
	}
}
