// Package isis implements the control-plane pieces needed to synchronize and
// compute routes over independent IS-IS Level-1 and Level-2 link-state
// databases.
//
// The package is intentionally self-contained: it has no dependencies outside
// the Go standard library.  LSPs are represented by the stable subset of ISO
// 10589 fields that matter to an LSDB synchronizer: LSP-ID, sequence number,
// remaining lifetime, the Attached and Overload bits, ISO Fletcher-16
// checksum, and small prefix/adjacency TLVs.
package isis

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net/netip"
	"sort"
	"strings"
)

const (
	// DefaultRemainingLifetime is the conventional initial LSP lifetime.
	DefaultRemainingLifetime uint16 = 1200
	// MaxSequenceNumber is the largest sequence number representable on wire.
	MaxSequenceNumber uint32 = 0xffffffff

	lspVersion = 1
)

var (
	// ErrInvalidLSPID indicates a malformed textual or binary LSP-ID.
	ErrInvalidLSPID = errors.New("isis: invalid LSP-ID")
	// ErrInvalidLSP indicates malformed LSP contents.
	ErrInvalidLSP = errors.New("isis: invalid LSP")
	// ErrInvalidChecksum indicates an LSP failed Fletcher-16 validation.
	ErrInvalidChecksum = errors.New("isis: invalid LSP checksum")
	// ErrSequenceExhausted indicates that no higher sequence number exists.
	ErrSequenceExhausted = errors.New("isis: LSP sequence number exhausted")
)

// Level identifies one of the two independent IS-IS routing levels.
type Level uint8

const (
	// Level1 is the intra-area level.
	Level1 Level = 1
	// Level2 is the inter-area/backbone level.
	Level2 Level = 2
)

// String returns the conventional level name.
func (l Level) String() string {
	switch l {
	case Level1:
		return "L1"
	case Level2:
		return "L2"
	default:
		return fmt.Sprintf("Level(%d)", uint8(l))
	}
}

// Valid reports whether l is a supported IS-IS level.
func (l Level) Valid() bool {
	return l == Level1 || l == Level2
}

// SystemID is the six-octet ISO system identifier used in IS-IS.
type SystemID [6]byte

// ParseSystemID parses xxxx.xxxx.xxxx (or 12 contiguous hex digits).
func ParseSystemID(text string) (SystemID, error) {
	var id SystemID
	compact := strings.NewReplacer(".", "", ":", "", "-", "", " ", "").Replace(strings.TrimSpace(text))
	if len(compact) != 12 {
		return id, fmt.Errorf("%w: %q", ErrInvalidLSPID, text)
	}
	raw, err := decodeHex(compact)
	if err != nil || len(raw) != len(id) {
		return id, fmt.Errorf("%w: %q", ErrInvalidLSPID, text)
	}
	copy(id[:], raw)
	return id, nil
}

// MustParseSystemID is ParseSystemID with panic-on-error semantics.
func MustParseSystemID(text string) SystemID {
	id, err := ParseSystemID(text)
	if err != nil {
		panic(err)
	}
	return id
}

// String formats the identifier as xxxx.xxxx.xxxx.
func (id SystemID) String() string {
	raw := id[:]
	return fmt.Sprintf("%02x%02x.%02x%02x.%02x%02x",
		raw[0], raw[1], raw[2], raw[3], raw[4], raw[5])
}

// Compare returns -1, 0, or 1 using the ISO lexical byte order.
func (id SystemID) Compare(other SystemID) int {
	for i := range id {
		if id[i] < other[i] {
			return -1
		}
		if id[i] > other[i] {
			return 1
		}
	}
	return 0
}

// LSPID is the eight-octet ISO LSP identifier:
//
//	SystemID (6 octets) . Pseudonode (1 octet) - Fragment (1 octet)
type LSPID struct {
	SystemID   SystemID
	Pseudonode uint8
	Fragment   uint8
}

// NewLSPID constructs a normal (non-pseudonode) LSP-ID.
func NewLSPID(systemID SystemID, fragment uint8) LSPID {
	return LSPID{SystemID: systemID, Fragment: fragment}
}

// ParseLSPID parses xxxx.xxxx.xxxx.xx-xx and the compact 16-hex-digit form.
func ParseLSPID(text string) (LSPID, error) {
	var id LSPID
	compact := strings.NewReplacer(".", "", ":", "", "-", "", " ", "").Replace(strings.TrimSpace(text))
	if len(compact) != 16 {
		return id, fmt.Errorf("%w: %q", ErrInvalidLSPID, text)
	}
	raw, err := decodeHex(compact)
	if err != nil || len(raw) != 8 {
		return id, fmt.Errorf("%w: %q", ErrInvalidLSPID, text)
	}
	copy(id.SystemID[:], raw[:6])
	id.Pseudonode = raw[6]
	id.Fragment = raw[7]
	return id, nil
}

// MustParseLSPID is ParseLSPID with panic-on-error semantics.
func MustParseLSPID(text string) LSPID {
	id, err := ParseLSPID(text)
	if err != nil {
		panic(err)
	}
	return id
}

// String formats the LSP-ID as xxxx.xxxx.xxxx.xx-xx.
func (id LSPID) String() string {
	return fmt.Sprintf("%s.%02x-%02x", id.SystemID, id.Pseudonode, id.Fragment)
}

// Compare returns -1, 0, or 1 using the ISO LSP-ID lexical order.
func (id LSPID) Compare(other LSPID) int {
	if cmp := id.SystemID.Compare(other.SystemID); cmp != 0 {
		return cmp
	}
	if id.Pseudonode < other.Pseudonode {
		return -1
	}
	if id.Pseudonode > other.Pseudonode {
		return 1
	}
	if id.Fragment < other.Fragment {
		return -1
	}
	if id.Fragment > other.Fragment {
		return 1
	}
	return 0
}

// IsPseudonode reports whether the LSP is a LAN pseudonode LSP.
func (id LSPID) IsPseudonode() bool {
	return id.Pseudonode != 0
}

// Prefix is an IP reachability entry carried by an LSP.
type Prefix struct {
	Prefix netip.Prefix
	Metric uint32
	// UpDown is the RFC 5302 up/down bit.  It is true only for a prefix
	// leaked downward from Level-2 into Level-1.
	UpDown bool
}

// IsLeaked reports whether the prefix carries Up/Down=1.
func (p Prefix) IsLeaked() bool {
	return p.UpDown
}

// Neighbor is an adjacency advertised by an LSP.  In IS-IS the adjacency
// identifies the remote system or pseudonode; fragment zero is the topology
// carrier for a normal system.
type Neighbor struct {
	LSPID  LSPID
	Metric uint32
}

// LSP is an ISO 10589 link-state PDU in the subset supported by this package.
//
// The remaining lifetime is deliberately excluded from the checksum exactly as
// specified by ISO 10589: aging a PDU must not require recomputing its
// Fletcher-16 checksum.
type LSP struct {
	LSPID             LSPID
	SeqNum            uint32
	RemainingLifetime uint16
	Checksum          uint16
	Attached          bool
	Overload          bool
	Prefixes          []Prefix
	Neighbors         []Neighbor
}

// NewLSP creates an unsigned LSP with the conventional initial lifetime.
func NewLSP(id LSPID, seq uint32) *LSP {
	return &LSP{
		LSPID:             id,
		SeqNum:            seq,
		RemainingLifetime: DefaultRemainingLifetime,
	}
}

// Clone returns a deep copy.
func (l LSP) Clone() LSP {
	clone := l
	clone.Prefixes = append([]Prefix(nil), l.Prefixes...)
	clone.Neighbors = append([]Neighbor(nil), l.Neighbors...)
	return clone
}

// IsPurge reports whether the PDU is a purge LSP.
func (l LSP) IsPurge() bool {
	return l.RemainingLifetime == 0
}

// Purge returns a zero-lifetime copy of the LSP with a valid checksum.
//
// ISO 10589 permits a purge to retain the sequence number of the LSP being
// purged.  Receivers compare the sequence number normally and a locally
// originated LSP that is purged is regenerated with a strictly greater
// sequence number by Synchronizer.ReceiveLSP.
func (l LSP) Purge() LSP {
	purge := l.Clone()
	purge.RemainingLifetime = 0
	purge.Seal()
	return purge
}

// NextSequence returns seq+1, rejecting the reserved exhausted value.
func NextSequence(seq uint32) (uint32, error) {
	if seq >= MaxSequenceNumber {
		return 0, ErrSequenceExhausted
	}
	return seq + 1, nil
}

// Fletcher16 computes the plain Fletcher-16 value over data:
//
//	c0 = (c0 + b) mod 255
//	c1 = (c1 + c0) mod 255
//	value = c1<<8 | c0
//
// ISO 8473 places a pair of check octets inside a PDU.  Use ISO8473Checksum
// for that placement; Fletcher16 is exposed for vectors and diagnostics.
func Fletcher16(data []byte) uint16 {
	var c0, c1 uint16
	for _, b := range data {
		c0 = (c0 + uint16(b)) % 255
		c1 = (c1 + c0) % 255
	}
	return c1<<8 | c0
}

// ISO8473Checksum computes the two check octets to place at checksumOffset and
// checksumOffset+1 so that a Fletcher scan over the complete PDU returns zero.
// The input bytes at those positions are treated as zero.
func ISO8473Checksum(data []byte, checksumOffset int) (uint16, error) {
	if checksumOffset < 0 || checksumOffset+1 >= len(data) {
		return 0, fmt.Errorf("%w: checksum offset %d outside %d-byte PDU", ErrInvalidLSP, checksumOffset, len(data))
	}
	var c0, c1 uint16
	for i, b := range data {
		if i == checksumOffset || i == checksumOffset+1 {
			b = 0
		}
		c0 = (c0 + uint16(b)) % 255
		c1 = (c1 + c0) % 255
	}
	// Two check bytes at k and k+1 must drive both running sums to zero.
	// With m bytes after k, the first check byte is m*c0-c1 (mod 255).
	m := len(data) - checksumOffset - 1
	x := (m*int(c0) - int(c1)) % 255
	if x <= 0 {
		x += 255
	}
	y := 510 - int(c0) - x
	if y > 255 {
		y -= 255
	}
	return uint16(x)<<8 | uint16(y), nil
}

// CheckISO8473Checksum verifies that a Fletcher scan over data (including the
// inserted check octets) succeeds.
func CheckISO8473Checksum(data []byte) bool {
	var c0, c1 uint16
	for _, b := range data {
		c0 = (c0 + uint16(b)) % 255
		c1 = (c1 + c0) % 255
	}
	return c0 == 0 && c1 == 0
}

// checksumRegion returns the LSP bytes covered by ISO 10589: everything from
// the LSP-ID onward.  The checksum field is included as two zero octets.
func (l LSP) checksumRegion() []byte {
	buf := make([]byte, 0, 32+len(l.Prefixes)*20+len(l.Neighbors)*12)
	encoding := l.lspIDBytes()
	buf = append(buf, encoding[:]...)
	var seq [4]byte
	binary.BigEndian.PutUint32(seq[:], l.SeqNum)
	buf = append(buf, seq[:]...)
	buf = append(buf, 0, 0) // checksum, at offset 12 in this region
	var flags byte
	if l.Attached {
		flags |= 0x01
	}
	if l.Overload {
		flags |= 0x02
	}
	buf = append(buf, flags, lspVersion)
	buf = appendUint16(buf, uint16(len(l.Prefixes)))
	buf = appendUint16(buf, uint16(len(l.Neighbors)))
	for _, p := range l.Prefixes {
		buf = appendPrefix(buf, p)
	}
	for _, n := range l.Neighbors {
		id := n.LSPID.lspIDBytes()
		buf = append(buf, id[:]...)
		buf = appendUint32(buf, n.Metric)
	}
	return buf
}

const lspChecksumOffset = 12 // 8-byte LSP-ID + 4-byte sequence number

// ComputeChecksum returns the ISO Fletcher-16 checksum of the LSP body.
func (l LSP) ComputeChecksum() uint16 {
	sum, err := ISO8473Checksum(l.checksumRegion(), lspChecksumOffset)
	if err != nil {
		panic(err)
	}
	return sum
}

// Seal recomputes and stores the LSP checksum.
func (l *LSP) Seal() {
	if l == nil {
		return
	}
	l.Checksum = l.ComputeChecksum()
}

// ChecksumValid reports whether the stored checksum matches the LSP contents.
func (l LSP) ChecksumValid() bool {
	return l.Checksum == l.ComputeChecksum()
}

// MarshalBinary encodes the LSP using a deterministic package-local format:
//
//	remaining lifetime (2), LSP body (see LSP.checksumRegion)
//
// The checksum protects everything from the LSP-ID onward but not the lifetime,
// matching ISO 10589 aging semantics.
func (l LSP) MarshalBinary() ([]byte, error) {
	if !l.ChecksumValid() {
		return nil, ErrInvalidChecksum
	}
	body := l.checksumRegion()
	// Replace the two zero checksum placeholders with the stored value.
	binary.BigEndian.PutUint16(body[lspChecksumOffset:lspChecksumOffset+2], l.Checksum)
	out := make([]byte, 2, 2+len(body))
	binary.BigEndian.PutUint16(out, l.RemainingLifetime)
	out = append(out, body...)
	return out, nil
}

// UnmarshalBinary decodes and strictly validates an LSP.
func UnmarshalBinary(data []byte) (LSP, error) {
	var l LSP
	if len(data) < 22 {
		return l, ErrInvalidLSP
	}
	l.RemainingLifetime = binary.BigEndian.Uint16(data[:2])
	body := data[2:]
	copy(l.LSPID.SystemID[:], body[:6])
	l.LSPID.Pseudonode = body[6]
	l.LSPID.Fragment = body[7]
	l.SeqNum = binary.BigEndian.Uint32(body[8:12])
	l.Checksum = binary.BigEndian.Uint16(body[lspChecksumOffset : lspChecksumOffset+2])
	checksumBody := append([]byte(nil), body...)
	binary.BigEndian.PutUint16(checksumBody[lspChecksumOffset:lspChecksumOffset+2], 0)
	computed, err := ISO8473Checksum(checksumBody, lspChecksumOffset)
	if err != nil || computed != l.Checksum {
		return LSP{}, ErrInvalidChecksum
	}
	if len(body) < 20 {
		return LSP{}, ErrInvalidLSP
	}
	offset := 12 + 2
	flags := body[offset]
	if body[offset+1] != lspVersion {
		return LSP{}, ErrInvalidLSP
	}
	l.Attached = flags&0x01 != 0
	l.Overload = flags&0x02 != 0
	offset += 2
	prefixCount := int(binary.BigEndian.Uint16(body[offset : offset+2]))
	neighborCount := int(binary.BigEndian.Uint16(body[offset+2 : offset+4]))
	offset += 4
	for i := 0; i < prefixCount; i++ {
		p, next, err := readPrefix(body, offset)
		if err != nil {
			return LSP{}, err
		}
		l.Prefixes = append(l.Prefixes, p)
		offset = next
	}
	for i := 0; i < neighborCount; i++ {
		if offset+12 > len(body) {
			return LSP{}, ErrInvalidLSP
		}
		var n Neighbor
		copy(n.LSPID.SystemID[:], body[offset:offset+6])
		n.LSPID.Pseudonode = body[offset+6]
		n.LSPID.Fragment = body[offset+7]
		n.Metric = binary.BigEndian.Uint32(body[offset+8 : offset+12])
		l.Neighbors = append(l.Neighbors, n)
		offset += 12
	}
	if offset != len(body) {
		return LSP{}, ErrInvalidLSP
	}
	if !l.ChecksumValid() {
		return LSP{}, ErrInvalidChecksum
	}
	return l, nil
}

// Validate verifies the LSP identity, checksum, and embedded counts.
func (l LSP) Validate() error {
	if !l.ChecksumValid() {
		return ErrInvalidChecksum
	}
	if len(l.Prefixes) > 0xffff || len(l.Neighbors) > 0xffff {
		return ErrInvalidLSP
	}
	for _, p := range l.Prefixes {
		if !p.Prefix.IsValid() {
			return fmt.Errorf("%w: invalid prefix", ErrInvalidLSP)
		}
		if p.Prefix != p.Prefix.Masked() {
			return fmt.Errorf("%w: prefix has host bits: %s", ErrInvalidLSP, p.Prefix)
		}
	}
	return nil
}

func (l LSP) lspIDBytes() [8]byte {
	return l.LSPID.lspIDBytes()
}

func (id LSPID) lspIDBytes() [8]byte {
	var out [8]byte
	copy(out[:6], id.SystemID[:])
	out[6] = id.Pseudonode
	out[7] = id.Fragment
	return out
}

func appendPrefix(dst []byte, p Prefix) []byte {
	addr := p.Prefix.Addr()
	if addr.Is4() {
		dst = append(dst, 4)
	} else {
		dst = append(dst, 6)
	}
	dst = append(dst, byte(p.Prefix.Bits()))
	raw := addr.As16()
	dst = append(dst, raw[:]...)
	dst = appendUint32(dst, p.Metric)
	if p.UpDown {
		dst = append(dst, 1)
	} else {
		dst = append(dst, 0)
	}
	return dst
}

func readPrefix(data []byte, offset int) (Prefix, int, error) {
	var p Prefix
	if offset+23 > len(data) {
		return p, offset, ErrInvalidLSP
	}
	family := data[offset]
	bits := int(data[offset+1])
	offset += 2
	if bits < 0 || bits > 128 {
		return p, offset, ErrInvalidLSP
	}
	var raw [16]byte
	copy(raw[:], data[offset:offset+16])
	offset += 16
	var addr netip.Addr
	switch family {
	case 4:
		if bits > 32 {
			return p, offset, ErrInvalidLSP
		}
		addr = netip.AddrFrom4([4]byte{raw[12], raw[13], raw[14], raw[15]})
	case 6:
		addr = netip.AddrFrom16(raw)
	default:
		return p, offset, ErrInvalidLSP
	}
	p.Prefix = netip.PrefixFrom(addr, bits).Masked()
	p.Metric = binary.BigEndian.Uint32(data[offset : offset+4])
	offset += 4
	p.UpDown = data[offset] != 0
	offset++
	return p, offset, nil
}

func appendUint16(dst []byte, value uint16) []byte {
	var raw [2]byte
	binary.BigEndian.PutUint16(raw[:], value)
	return append(dst, raw[:]...)
}

func appendUint32(dst []byte, value uint32) []byte {
	var raw [4]byte
	binary.BigEndian.PutUint32(raw[:], value)
	return append(dst, raw[:]...)
}

func decodeHex(text string) ([]byte, error) {
	if len(text)%2 != 0 {
		return nil, ErrInvalidLSPID
	}
	out := make([]byte, len(text)/2)
	for i := 0; i < len(text); i += 2 {
		high, ok := hexNibble(text[i])
		if !ok {
			return nil, ErrInvalidLSPID
		}
		low, ok := hexNibble(text[i+1])
		if !ok {
			return nil, ErrInvalidLSPID
		}
		out[i/2] = high<<4 | low
	}
	return out, nil
}

func hexNibble(b byte) (byte, bool) {
	switch {
	case b >= '0' && b <= '9':
		return b - '0', true
	case b >= 'a' && b <= 'f':
		return b - 'a' + 10, true
	case b >= 'A' && b <= 'F':
		return b - 'A' + 10, true
	default:
		return 0, false
	}
}

// SortLSPIDs sorts IDs into ISO lexical order.
func SortLSPIDs(ids []LSPID) {
	sort.Slice(ids, func(i, j int) bool { return ids[i].Compare(ids[j]) < 0 })
}
