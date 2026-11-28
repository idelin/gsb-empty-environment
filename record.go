package nsec3

import (
	"bytes"
	"encoding/binary"
	"errors"
	"fmt"
)

const (
	// HashAlgorithmSHA1 is the only hash algorithm defined for NSEC3.
	HashAlgorithmSHA1 uint8 = 1

	// FlagOptOut is the Opt-Out bit in the NSEC3 flags octet.
	FlagOptOut uint8 = 1
)

// ErrInvalidNSEC3 is returned for malformed NSEC3 or NSEC3PARAM data.
var ErrInvalidNSEC3 = errors.New("nsec3: invalid NSEC3 record")

// ErrUnsupportedAlgorithm is returned for NSEC3 hash algorithms other than
// SHA-1.
var ErrUnsupportedAlgorithm = errors.New("nsec3: unsupported NSEC3 hash algorithm")

// NSEC3Params is the NSEC3PARAM data shared by every NSEC3 record in a chain.
type NSEC3Params struct {
	Salt       []byte
	Iterations uint16
}

// NSEC3Param is an alias for NSEC3Params.
type NSEC3Param = NSEC3Params

// Equal reports whether two parameter sets are identical.
func (p NSEC3Params) Equal(other NSEC3Params) bool {
	return p.Iterations == other.Iterations && bytes.Equal(p.Salt, other.Salt)
}

func (p NSEC3Params) validate(maxIterations uint16) error {
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if p.Iterations > maxIterations {
		return fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, p.Iterations, maxIterations)
	}
	if len(p.Salt) > 255 {
		return fmt.Errorf("%w: salt exceeds 255 octets", ErrInvalidNSEC3)
	}
	return nil
}

// NSEC3Record is a single NSEC3 RR. OwnerHash is the decoded first label of
// the RR owner name. NextHash and OwnerHash are SHA-1 digest octet strings
// when HashAlgorithm is HashAlgorithmSHA1. The RR's type bitmap describes the
// original owner name, not the hashed owner name.
type NSEC3Record struct {
	OwnerHash     []byte
	NextHash      []byte
	HashAlgorithm uint8
	Flags         uint8
	Iterations    uint16
	Salt          []byte
	Types         TypeBitmap
}

// NewNSEC3Record constructs a SHA-1 NSEC3 record with no flags.
func NewNSEC3Record(ownerHash, nextHash, salt []byte, iterations uint16, types ...uint16) NSEC3Record {
	return NSEC3Record{
		OwnerHash:     append([]byte(nil), ownerHash...),
		NextHash:      append([]byte(nil), nextHash...),
		HashAlgorithm: HashAlgorithmSHA1,
		Iterations:    iterations,
		Salt:          append([]byte(nil), salt...),
		Types:         NewTypeBitmap(types...),
	}
}

// OptOut reports whether the Opt-Out flag is set.
func (r NSEC3Record) OptOut() bool {
	return r.Flags&FlagOptOut != 0
}

// Clone returns a deep copy of the record.
func (r NSEC3Record) Clone() NSEC3Record {
	return NSEC3Record{
		OwnerHash:     append([]byte(nil), r.OwnerHash...),
		NextHash:      append([]byte(nil), r.NextHash...),
		HashAlgorithm: r.HashAlgorithm,
		Flags:         r.Flags,
		Iterations:    r.Iterations,
		Salt:          append([]byte(nil), r.Salt...),
		Types:         append(TypeBitmap(nil), r.Types...),
	}
}

// Validate checks the record invariants. If params is non-nil, the record's
// salt and iteration count must match it. maxIterations of zero selects
// DefaultMaxIterations. OwnerHash may be nil for a standalone RDATA value but
// must be 20 octets when present.
func (r NSEC3Record) Validate(params *NSEC3Params, maxIterations uint16) error {
	if r.HashAlgorithm != HashAlgorithmSHA1 {
		return fmt.Errorf("%w: %d", ErrUnsupportedAlgorithm, r.HashAlgorithm)
	}
	if r.Flags & ^FlagOptOut != 0 {
		return fmt.Errorf("%w: reserved flag bits are set", ErrInvalidNSEC3)
	}
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if r.Iterations > maxIterations {
		return fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, r.Iterations, maxIterations)
	}
	if len(r.Salt) > 255 {
		return fmt.Errorf("%w: salt exceeds 255 octets", ErrInvalidNSEC3)
	}
	if len(r.NextHash) != sha1Size {
		return fmt.Errorf("%w: next hash length is %d, want %d", ErrInvalidNSEC3, len(r.NextHash), sha1Size)
	}
	if r.OwnerHash != nil && len(r.OwnerHash) != sha1Size {
		return fmt.Errorf("%w: owner hash length is %d, want %d", ErrInvalidNSEC3, len(r.OwnerHash), sha1Size)
	}
	if params != nil {
		if r.Iterations != params.Iterations {
			return fmt.Errorf("%w: iteration count does not match NSEC3PARAM", ErrInvalidNSEC3)
		}
		if !bytes.Equal(r.Salt, params.Salt) {
			return fmt.Errorf("%w: salt does not match NSEC3PARAM", ErrInvalidNSEC3)
		}
	}
	if _, err := r.Types.Encode(); err != nil {
		return err
	}
	return nil
}

const sha1Size = 20

// MarshalRData encodes the NSEC3 RDATA. The RR owner hash label is not part of
// RDATA and is therefore not encoded.
func (r NSEC3Record) MarshalRData() ([]byte, error) {
	return r.MarshalRDataWithLimit(DefaultMaxIterations)
}

// MarshalRDataWithLimit is MarshalRData with a custom iteration limit.
func (r NSEC3Record) MarshalRDataWithLimit(maxIterations uint16) ([]byte, error) {
	if err := r.Validate(nil, maxIterations); err != nil {
		return nil, err
	}
	bitmap, err := r.Types.Encode()
	if err != nil {
		return nil, err
	}
	out := make([]byte, 0, 5+1+len(r.Salt)+1+len(r.NextHash)+len(bitmap))
	out = append(out, r.HashAlgorithm, r.Flags)
	out = append(out, byte(r.Iterations>>8), byte(r.Iterations))
	out = append(out, byte(len(r.Salt)))
	out = append(out, r.Salt...)
	out = append(out, byte(len(r.NextHash)))
	out = append(out, r.NextHash...)
	out = append(out, bitmap...)
	return out, nil
}

// OwnerLabel returns the Base32Hex hash label of the NSEC3 owner.
func (r NSEC3Record) OwnerLabel() string {
	return Base32HexEncode(r.OwnerHash)
}

// OwnerName returns the hashed owner name below apex.
func (r NSEC3Record) OwnerName(apex string) (string, error) {
	zone, err := parseName(apex)
	if err != nil {
		return "", err
	}
	owner, err := zone.appendLabel(r.OwnerLabel())
	if err != nil {
		return "", err
	}
	return owner.String(), nil
}

// ParseNSEC3RData decodes NSEC3 RDATA using the default iteration limit.
func ParseNSEC3RData(data []byte) (*NSEC3Record, error) {
	return ParseNSEC3RDataWithLimit(data, DefaultMaxIterations)
}

// ParseNSEC3RDataWithLimit strictly decodes NSEC3 RDATA. Reserved flag bits,
// unsupported algorithms, non-20-octet hashes, excessive iterations, and
// malformed type bitmaps are rejected.
func ParseNSEC3RDataWithLimit(data []byte, maxIterations uint16) (*NSEC3Record, error) {
	if len(data) < 6 {
		return nil, fmt.Errorf("%w: RDATA too short", ErrInvalidNSEC3)
	}
	algorithm := data[0]
	if algorithm != HashAlgorithmSHA1 {
		return nil, fmt.Errorf("%w: %d", ErrUnsupportedAlgorithm, algorithm)
	}
	flags := data[1]
	if flags & ^FlagOptOut != 0 {
		return nil, fmt.Errorf("%w: reserved flag bits are set", ErrInvalidNSEC3)
	}
	iterations := binary.BigEndian.Uint16(data[2:4])
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if iterations > maxIterations {
		return nil, fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, iterations, maxIterations)
	}

	saltLength := int(data[4])
	if 5+saltLength > len(data) {
		return nil, fmt.Errorf("%w: truncated salt", ErrInvalidNSEC3)
	}
	salt := append([]byte(nil), data[5:5+saltLength]...)
	pos := 5 + saltLength
	if pos >= len(data) {
		return nil, fmt.Errorf("%w: missing hash length", ErrInvalidNSEC3)
	}
	hashLength := int(data[pos])
	pos++
	if hashLength != sha1Size {
		return nil, fmt.Errorf("%w: hash length is %d, want %d", ErrInvalidNSEC3, hashLength, sha1Size)
	}
	if pos+hashLength > len(data) {
		return nil, fmt.Errorf("%w: truncated next hash", ErrInvalidNSEC3)
	}
	nextHash := append([]byte(nil), data[pos:pos+hashLength]...)
	pos += hashLength
	types, err := ParseTypeBitmap(data[pos:])
	if err != nil {
		return nil, err
	}
	return &NSEC3Record{
		NextHash:      nextHash,
		HashAlgorithm: algorithm,
		Flags:         flags,
		Iterations:    iterations,
		Salt:          salt,
		Types:         types,
	}, nil
}

// ParseNSEC3RR parses an NSEC3 RR from its presentation-format owner name and
// RDATA. The owner's first label must be a 32-character Base32Hex SHA-1 hash.
func ParseNSEC3RR(owner string, rdata []byte) (*NSEC3Record, error) {
	ownerName, err := parseName(owner)
	if err != nil {
		return nil, err
	}
	if len(ownerName.labels) == 0 {
		return nil, fmt.Errorf("%w: NSEC3 owner is the root", ErrInvalidNSEC3)
	}
	hash, err := Base32HexDecode(string(ownerName.labels[0]))
	if err != nil {
		return nil, err
	}
	if len(hash) != sha1Size {
		return nil, fmt.Errorf("%w: owner hash length is %d, want %d", ErrInvalidNSEC3, len(hash), sha1Size)
	}
	record, err := ParseNSEC3RData(rdata)
	if err != nil {
		return nil, err
	}
	record.OwnerHash = hash
	return record, nil
}

// ParseNSEC3Record is an alias for ParseNSEC3RR.
func ParseNSEC3Record(owner string, rdata []byte) (*NSEC3Record, error) {
	return ParseNSEC3RR(owner, rdata)
}

// MarshalNSEC3PARAM encodes NSEC3PARAM RDATA with algorithm SHA-1 and flags 0.
func MarshalNSEC3PARAM(params NSEC3Params) ([]byte, error) {
	if err := params.validate(DefaultMaxIterations); err != nil {
		return nil, err
	}
	out := make([]byte, 0, 5+len(params.Salt))
	out = append(out, HashAlgorithmSHA1, 0, byte(params.Iterations>>8), byte(params.Iterations), byte(len(params.Salt)))
	out = append(out, params.Salt...)
	return out, nil
}

// ParseNSEC3PARAM decodes NSEC3PARAM RDATA.
func ParseNSEC3PARAM(data []byte) (NSEC3Params, error) {
	return ParseNSEC3PARAMWithLimit(data, DefaultMaxIterations)
}

// ParseNSEC3PARAMWithLimit is ParseNSEC3PARAM with an explicit iteration
// limit.
func ParseNSEC3PARAMWithLimit(data []byte, maxIterations uint16) (NSEC3Params, error) {
	if len(data) < 5 {
		return NSEC3Params{}, fmt.Errorf("%w: NSEC3PARAM too short", ErrInvalidNSEC3)
	}
	if data[0] != HashAlgorithmSHA1 {
		return NSEC3Params{}, fmt.Errorf("%w: %d", ErrUnsupportedAlgorithm, data[0])
	}
	if data[1] != 0 {
		return NSEC3Params{}, fmt.Errorf("%w: NSEC3PARAM flags must be zero", ErrInvalidNSEC3)
	}
	saltLength := int(data[4])
	if 5+saltLength != len(data) {
		return NSEC3Params{}, fmt.Errorf("%w: invalid NSEC3PARAM salt length", ErrInvalidNSEC3)
	}
	iterations := binary.BigEndian.Uint16(data[2:4])
	if maxIterations == 0 {
		maxIterations = DefaultMaxIterations
	}
	if iterations > maxIterations {
		return NSEC3Params{}, fmt.Errorf("%w: %d > %d", ErrIterationsTooHigh, iterations, maxIterations)
	}
	return NSEC3Params{
		Salt:       append([]byte(nil), data[5:]...),
		Iterations: iterations,
	}, nil
}

// CoversHash reports whether hash lies strictly inside the closed hash-ring
// interval (OwnerHash, NextHash), accounting for the final record's wrap from
// the largest hash back to the smallest. An exact owner or next-hash match is
// not covered.
func CoversHash(record NSEC3Record, hash []byte) bool {
	if len(hash) == 0 || len(record.OwnerHash) == 0 || len(record.NextHash) == 0 {
		return false
	}
	if bytes.Equal(hash, record.OwnerHash) {
		return false
	}
	cmpOwner := bytes.Compare(record.OwnerHash, hash)
	cmpNext := bytes.Compare(hash, record.NextHash)
	if bytes.Compare(record.OwnerHash, record.NextHash) < 0 {
		return cmpOwner < 0 && cmpNext < 0
	}
	return cmpOwner < 0 || cmpNext < 0
}

// NSEC3Covers is an alias for CoversHash.
func NSEC3Covers(record NSEC3Record, hash []byte) bool { return CoversHash(record, hash) }
