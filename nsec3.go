package dnssec

import (
	"bytes"
	"crypto/sha1"
	"fmt"
	"sort"
)

// NSEC3Params are the parameters that must be identical across every NSEC3
// record in one proof.
type NSEC3Params struct {
	HashAlgorithm uint8
	Iterations    uint16
	Salt          []byte
}

// NSEC3Record is the parsed RFC 5155 NSEC3 RDATA plus its owner hash.
//
// Owner is the complete NSEC3 owner name when the record came from a DNS
// message.  OwnerHash is the decoded first label.  For manually constructed
// records either Owner or OwnerHash may be supplied; NewNSEC3Set normalizes
// and validates both.
type NSEC3Record struct {
	Owner         string
	OwnerHash     []byte
	HashAlgorithm uint8
	Flags         uint8
	Iterations    uint16
	Salt          []byte
	NextHash      []byte
	Types         []uint16
	TypeBitmap    []byte
	OptOut        bool
}

// HashNSEC3 calculates an RFC 5155 section 5 SHA-1 hash, including the
// additional iterations.  The name is converted to canonical lower-case wire
// form before hashing.  A zero maxIterations means
// DefaultMaxNSEC3Iterations.
func HashNSEC3(name string, salt []byte, iterations uint16, maxIterations uint16) ([]byte, error) {
	return NSEC3HashWithAlgorithm(name, 1, iterations, salt, maxIterations)
}

// NSEC3Hash calculates a SHA-1 NSEC3 hash with the default iteration limit.
func NSEC3Hash(name string, salt []byte, iterations uint16) ([]byte, error) {
	return HashNSEC3(name, salt, iterations, 0)
}

// NSEC3HashSHA1 is an alias for NSEC3Hash.
func NSEC3HashSHA1(name string, salt []byte, iterations uint16) ([]byte, error) {
	return HashNSEC3(name, salt, iterations, 0)
}

// NSEC3HashIterations is an alias for NSEC3Hash with iteration-first
// argument order.
func NSEC3HashIterations(name string, iterations uint16, salt []byte) ([]byte, error) {
	return NSEC3Hash(name, salt, iterations)
}

// NSEC3HashWithAlgorithm calculates a hash for the requested algorithm.
// Algorithm 1 (SHA-1) is the only algorithm defined by RFC 5155.
func NSEC3HashWithAlgorithm(name string, algorithm uint8, iterations uint16, salt []byte, maxIterations uint16) ([]byte, error) {
	if algorithm != 1 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedHashAlgorithm, algorithm)
	}
	limit := maxIterations
	if limit == 0 {
		limit = DefaultMaxNSEC3Iterations
	}
	if iterations > limit {
		return nil, fmt.Errorf("%w: %d > %d", ErrTooManyIterations, iterations, limit)
	}

	n, err := ParseName(name)
	if err != nil {
		return nil, err
	}
	wire, err := n.CanonicalWire()
	if err != nil {
		return nil, err
	}

	h := sha1.New()
	_, _ = h.Write(wire)
	_, _ = h.Write(salt)
	sum := h.Sum(nil)
	for i := uint32(0); i < uint32(iterations); i++ {
		h.Reset()
		_, _ = h.Write(sum)
		_, _ = h.Write(salt)
		sum = h.Sum(sum[:0])
	}
	return append([]byte(nil), sum...), nil
}

// ParseTypeBitMaps parses the RFC 4034 window-block format used by NSEC3.
// Window numbers must be strictly increasing, each bitmap length must be
// between 1 and 32, and trailing zero octets are rejected.
func ParseTypeBitMaps(data []byte) ([]uint16, error) {
	types := make([]uint16, 0)
	lastWindow := -1
	for off := 0; off < len(data); {
		if len(data)-off < 2 {
			return nil, fmt.Errorf("%w: truncated window header", ErrInvalidTypeBitmap)
		}
		window := int(data[off])
		length := int(data[off+1])
		off += 2
		if length == 0 || length > 32 {
			return nil, fmt.Errorf("%w: window %d length %d", ErrInvalidTypeBitmap, window, length)
		}
		if window <= lastWindow {
			return nil, fmt.Errorf("%w: window %d is not ascending", ErrInvalidTypeBitmap, window)
		}
		if len(data)-off < length {
			return nil, fmt.Errorf("%w: truncated window %d", ErrInvalidTypeBitmap, window)
		}
		bitmap := data[off : off+length]
		off += length
		if bitmap[len(bitmap)-1] == 0 {
			return nil, fmt.Errorf("%w: window %d has trailing zero octet", ErrInvalidTypeBitmap, window)
		}
		for octet, b := range bitmap {
			for bit := 0; bit < 8; bit++ {
				if b&(0x80>>bit) == 0 {
					continue
				}
				rrType := window*256 + octet*8 + bit
				if rrType > 65535 {
					return nil, fmt.Errorf("%w: type value out of range", ErrInvalidTypeBitmap)
				}
				types = append(types, uint16(rrType))
			}
		}
		lastWindow = window
	}
	sort.Slice(types, func(i, j int) bool { return types[i] < types[j] })
	return types, nil
}

// EncodeTypeBitMaps encodes a set of RR types in RFC 4034 window-block
// format.  Duplicate values are removed and window blocks are emitted in
// ascending order.
func EncodeTypeBitMaps(types []uint16) ([]byte, error) {
	if len(types) == 0 {
		return []byte{}, nil
	}
	sorted := append([]uint16(nil), types...)
	sort.Slice(sorted, func(i, j int) bool { return sorted[i] < sorted[j] })

	out := make([]byte, 0, len(sorted)+2)
	for i := 0; i < len(sorted); {
		window := sorted[i] / 256
		j := i
		maxOctet := 0
		for j < len(sorted) && sorted[j]/256 == window {
			octet := int(sorted[j]%256) / 8
			if octet > maxOctet {
				maxOctet = octet
			}
			j++
		}
		bitmap := make([]byte, maxOctet+1)
		for k := i; k < j; k++ {
			low := int(sorted[k] % 256)
			bitmap[low/8] |= 0x80 >> uint(low%8)
		}
		out = append(out, byte(window), byte(len(bitmap)))
		out = append(out, bitmap...)
		i = j
	}
	return out, nil
}

// HasType reports whether the Type Bit Maps set contains rrType.
func (r *NSEC3Record) HasType(rrType uint16) bool {
	for _, typ := range r.Types {
		if typ == rrType {
			return true
		}
	}
	return false
}

// ParseNSEC3 parses NSEC3 RDATA.  Structural validation is performed here;
// algorithm and iteration policy are enforced by NewNSEC3Set and the hash
// functions.
func ParseNSEC3(rdata []byte) (*NSEC3Record, error) {
	if len(rdata) < 5 {
		return nil, fmt.Errorf("%w: short NSEC3 RDATA", ErrInvalidNSEC3)
	}
	r := &NSEC3Record{
		HashAlgorithm: rdata[0],
		Flags:         rdata[1],
		Iterations:    uint16(rdata[2])<<8 | uint16(rdata[3]),
		OptOut:        rdata[1]&0x01 != 0,
	}
	off := 4
	saltLen := int(rdata[off])
	off++
	if len(rdata)-off < saltLen {
		return nil, fmt.Errorf("%w: truncated salt", ErrInvalidNSEC3)
	}
	r.Salt = append([]byte(nil), rdata[off:off+saltLen]...)
	off += saltLen
	if off >= len(rdata) {
		return nil, fmt.Errorf("%w: missing next hash length", ErrInvalidNSEC3)
	}
	hashLen := int(rdata[off])
	off++
	if hashLen == 0 {
		return nil, fmt.Errorf("%w: empty next hash", ErrInvalidNSEC3)
	}
	if len(rdata)-off < hashLen {
		return nil, fmt.Errorf("%w: truncated next hash", ErrInvalidNSEC3)
	}
	if r.HashAlgorithm == 1 && hashLen != sha1.Size {
		return nil, fmt.Errorf("%w: SHA-1 next hash length %d", ErrInvalidNSEC3, hashLen)
	}
	r.NextHash = append([]byte(nil), rdata[off:off+hashLen]...)
	off += hashLen
	r.TypeBitmap = append([]byte(nil), rdata[off:]...)
	types, err := ParseTypeBitMaps(r.TypeBitmap)
	if err != nil {
		return nil, err
	}
	r.Types = types
	return r, nil
}

// ParseNSEC3Record is an alias for ParseNSEC3.
func ParseNSEC3Record(rdata []byte) (*NSEC3Record, error) { return ParseNSEC3(rdata) }

// MarshalNSEC3RData serializes NSEC3 RDATA without name compression.
func MarshalNSEC3RData(r *NSEC3Record) ([]byte, error) {
	if r == nil {
		return nil, fmt.Errorf("%w: nil record", ErrInvalidNSEC3)
	}
	if len(r.Salt) > 255 {
		return nil, fmt.Errorf("%w: salt exceeds 255 octets", ErrInvalidNSEC3)
	}
	if len(r.NextHash) == 0 || len(r.NextHash) > 255 {
		return nil, fmt.Errorf("%w: invalid next hash length %d", ErrInvalidNSEC3, len(r.NextHash))
	}
	var bitmap []byte
	var err error
	switch {
	case r.Types != nil:
		bitmap, err = EncodeTypeBitMaps(r.Types)
	case r.TypeBitmap != nil:
		if _, parseErr := ParseTypeBitMaps(r.TypeBitmap); parseErr != nil {
			return nil, parseErr
		}
		bitmap = append([]byte(nil), r.TypeBitmap...)
	default:
		bitmap = []byte{}
	}
	if err != nil {
		return nil, err
	}

	out := make([]byte, 0, 5+len(r.Salt)+len(r.NextHash)+len(bitmap))
	out = append(out, r.HashAlgorithm, r.Flags)
	out = append(out, byte(r.Iterations>>8), byte(r.Iterations))
	out = append(out, byte(len(r.Salt)))
	out = append(out, r.Salt...)
	out = append(out, byte(len(r.NextHash)))
	out = append(out, r.NextHash...)
	out = append(out, bitmap...)
	return out, nil
}

// DecodeNSEC3OwnerHash decodes the leftmost base32hex label of an NSEC3 owner
// name.
func DecodeNSEC3OwnerHash(owner string) ([]byte, error) {
	n, err := ParseName(owner)
	if err != nil {
		return nil, err
	}
	if len(n.labels) == 0 {
		return nil, fmt.Errorf("%w: root cannot be an NSEC3 owner", ErrInvalidNSEC3)
	}
	hash, err := DecodeBase32Hex(string(n.labels[0]))
	if err != nil {
		return nil, fmt.Errorf("%w: owner label: %w", ErrInvalidNSEC3, err)
	}
	return hash, nil
}

// NSEC3OwnerHash is an alias for DecodeNSEC3OwnerHash.
func NSEC3OwnerHash(owner string) ([]byte, error) { return DecodeNSEC3OwnerHash(owner) }

// NSEC3Covers reports whether target lies strictly inside the circular
// interval (owner, next).  If owner == next the interval covers every hash
// except owner.  A wrap-around interval covers targets greater than owner or
// less than next.
func NSEC3Covers(owner, next, target []byte) bool {
	switch bytes.Compare(owner, next) {
	case 0:
		return !bytes.Equal(owner, target)
	case -1:
		return bytes.Compare(owner, target) < 0 && bytes.Compare(target, next) < 0
	default:
		return bytes.Compare(target, owner) > 0 || bytes.Compare(target, next) < 0
	}
}

// NSEC3HashInInterval is an alias for NSEC3Covers.
func NSEC3HashInInterval(owner, next, target []byte) bool {
	return NSEC3Covers(owner, next, target)
}

// CoversHash reports whether this record's interval covers target.
func (r *NSEC3Record) CoversHash(target []byte) bool {
	return NSEC3Covers(r.OwnerHash, r.NextHash, target)
}

// MatchesHash reports whether target equals this record's owner hash.
func (r *NSEC3Record) MatchesHash(target []byte) bool {
	return bytes.Equal(r.OwnerHash, target)
}

// NSEC3Set is a parameter-normalized collection of NSEC3 records.
type NSEC3Set struct {
	Records       []NSEC3Record
	HashAlgorithm uint8
	Iterations    uint16
	Salt          []byte
	maxIterations uint16
}

// NewNSEC3Set validates and copies records.  Every record must use the same
// algorithm, iteration count, and salt.  SHA-1 next hashes and owner hashes
// must be 20 octets.
func NewNSEC3Set(records []NSEC3Record, maxIterations uint16) (*NSEC3Set, error) {
	if maxIterations == 0 {
		maxIterations = DefaultMaxNSEC3Iterations
	}
	if len(records) == 0 {
		return &NSEC3Set{HashAlgorithm: 1, maxIterations: maxIterations}, nil
	}

	set := &NSEC3Set{
		Records:       make([]NSEC3Record, len(records)),
		maxIterations: maxIterations,
	}
	first := records[0]
	seenOwners := make(map[string]struct{}, len(records))
	for i := range records {
		if i != 0 {
			current := records[i]
			if current.HashAlgorithm != first.HashAlgorithm ||
				current.Iterations != first.Iterations ||
				!bytes.Equal(current.Salt, first.Salt) {
				return nil, fmt.Errorf("%w: record %d", ErrMixedNSEC3Parameters, i)
			}
		}
		r, err := normalizeNSEC3Record(records[i], maxIterations)
		if err != nil {
			return nil, fmt.Errorf("record %d: %w", i, err)
		}
		if i == 0 {
			set.HashAlgorithm = r.HashAlgorithm
			set.Iterations = r.Iterations
			set.Salt = append([]byte(nil), r.Salt...)
		} else {
			if r.HashAlgorithm != set.HashAlgorithm ||
				r.Iterations != set.Iterations ||
				!bytes.Equal(r.Salt, set.Salt) {
				return nil, fmt.Errorf("%w: record %d", ErrMixedNSEC3Parameters, i)
			}
		}
		key := string(r.OwnerHash)
		if _, exists := seenOwners[key]; exists {
			return nil, fmt.Errorf("%w: duplicate owner hash %s", ErrInvalidNSEC3, EncodeBase32Hex(r.OwnerHash))
		}
		seenOwners[key] = struct{}{}
		set.Records[i] = r
	}
	return set, nil
}

func normalizeNSEC3Record(in NSEC3Record, maxIterations uint16) (NSEC3Record, error) {
	r := in
	r.Salt = append([]byte(nil), in.Salt...)
	r.NextHash = append([]byte(nil), in.NextHash...)
	r.OwnerHash = append([]byte(nil), in.OwnerHash...)
	r.Types = append([]uint16(nil), in.Types...)
	r.TypeBitmap = append([]byte(nil), in.TypeBitmap...)

	if r.Flags&^0x01 != 0 {
		return NSEC3Record{}, fmt.Errorf("%w: unknown flags 0x%02x", ErrInvalidNSEC3, r.Flags)
	}
	if r.OptOut {
		r.Flags |= 0x01
	} else {
		r.OptOut = r.Flags&0x01 != 0
	}
	if r.HashAlgorithm != 1 {
		return NSEC3Record{}, fmt.Errorf("%w: %d", ErrUnsupportedHashAlgorithm, r.HashAlgorithm)
	}
	if r.Iterations > maxIterations {
		return NSEC3Record{}, fmt.Errorf("%w: %d > %d", ErrTooManyIterations, r.Iterations, maxIterations)
	}
	if len(r.NextHash) != sha1.Size {
		return NSEC3Record{}, fmt.Errorf("%w: next hash length %d", ErrInvalidNSEC3, len(r.NextHash))
	}

	if r.Owner != "" {
		ownerHash, err := DecodeNSEC3OwnerHash(r.Owner)
		if err != nil {
			return NSEC3Record{}, err
		}
		if len(r.OwnerHash) != 0 && !bytes.Equal(r.OwnerHash, ownerHash) {
			return NSEC3Record{}, fmt.Errorf("%w: owner hash does not match owner", ErrInvalidNSEC3)
		}
		r.OwnerHash = ownerHash
	}
	if len(r.OwnerHash) != sha1.Size {
		return NSEC3Record{}, fmt.Errorf("%w: owner hash length %d", ErrInvalidNSEC3, len(r.OwnerHash))
	}

	if r.TypeBitmap != nil {
		types, err := ParseTypeBitMaps(r.TypeBitmap)
		if err != nil {
			return NSEC3Record{}, err
		}
		if r.Types != nil && !sameTypeSet(r.Types, types) {
			return NSEC3Record{}, fmt.Errorf("%w: decoded types disagree with bitmap", ErrInvalidNSEC3)
		}
		r.Types = types
	} else if r.Types == nil {
		r.Types = []uint16{}
	}
	return r, nil
}

func sameTypeSet(a, b []uint16) bool {
	as := append([]uint16(nil), a...)
	bs := append([]uint16(nil), b...)
	sort.Slice(as, func(i, j int) bool { return as[i] < as[j] })
	sort.Slice(bs, func(i, j int) bool { return bs[i] < bs[j] })
	as = compactTypes(as)
	bs = compactTypes(bs)
	return bytes.Equal(uint16sToBytes(as), uint16sToBytes(bs))
}

func compactTypes(in []uint16) []uint16 {
	if len(in) == 0 {
		return in
	}
	out := in[:1]
	for _, v := range in[1:] {
		if v != out[len(out)-1] {
			out = append(out, v)
		}
	}
	return out
}

func uint16sToBytes(in []uint16) []byte {
	out := make([]byte, len(in)*2)
	for i, v := range in {
		out[i*2] = byte(v >> 8)
		out[i*2+1] = byte(v)
	}
	return out
}

// ValidateNSEC3Set checks a set using the default iteration limit.
func ValidateNSEC3Set(records []NSEC3Record) error {
	_, err := NewNSEC3Set(records, 0)
	return err
}

// ValidateNSEC3SetWithLimit checks a set using an explicit iteration limit.
func ValidateNSEC3SetWithLimit(records []NSEC3Record, maxIterations uint16) error {
	_, err := NewNSEC3Set(records, maxIterations)
	return err
}

// HashName hashes a name using the set's parameters.
func (s *NSEC3Set) HashName(name string) ([]byte, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil set", ErrInvalidNSEC3)
	}
	return NSEC3HashWithAlgorithm(name, s.HashAlgorithm, s.Iterations, s.Salt, s.maxIterations)
}

// Params returns a copy of the set's NSEC3 parameters.
func (s *NSEC3Set) Params() NSEC3Params {
	if s == nil {
		return NSEC3Params{}
	}
	return NSEC3Params{
		HashAlgorithm: s.HashAlgorithm,
		Iterations:    s.Iterations,
		Salt:          append([]byte(nil), s.Salt...),
	}
}
