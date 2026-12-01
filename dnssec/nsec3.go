package dnssec

import (
	"bytes"
	"crypto/sha1"
	"encoding/base32"
	"encoding/binary"
	"errors"
	"fmt"
	"strings"
)

// DefaultMaxNSEC3Iterations is the fail-closed limit inspired by RFC 9276's
// guidance that resolvers reject or downgrade NSEC3 payloads with large counts.
const DefaultMaxNSEC3Iterations = 100

// NSEC3Record is a parsed RFC 5155 NSEC3 RR.
type NSEC3Record struct {
	RR            *RR
	HashAlgorithm uint8
	Flags         uint8
	Iterations    uint16
	Salt          []byte
	NextHash      []byte
	Bitmap        []byte
	TypeBitmap    *TypeBitmap
	OwnerHash     []byte
	ZoneWire      []byte
}

// BitmapBlock is one RFC 4034 type-bit-map window.
type BitmapBlock struct {
	Window uint8
	Length uint8
	Data   []byte
}

// TypeBitmap is a parsed DNS type bitmap.
type TypeBitmap struct {
	Raw    []byte
	Blocks []BitmapBlock
}

// ParseNSEC3 parses an NSEC3 RR and decodes its base32 owner hash label.
func ParseNSEC3(rr *RR) (*NSEC3Record, error) {
	if rr == nil {
		return nil, fmt.Errorf("%w: nil NSEC3 RR", ErrNSEC3)
	}
	if rr.Type != TypeNSEC3 {
		return nil, fmt.Errorf("%w: expected NSEC3 type %d, got %d", ErrNSEC3, TypeNSEC3, rr.Type)
	}
	rd := rr.RData
	if len(rd) < 5 {
		return nil, fmt.Errorf("%w: RDATA too short", ErrTruncated)
	}
	hashAlgorithm := rd[0]
	if hashAlgorithm != NSEC3HashSHA1 {
		return nil, fmt.Errorf("%w: unsupported NSEC3 hash algorithm %d", ErrUnsupportedAlgorithm, hashAlgorithm)
	}
	flags := rd[1]
	iterations := binary.BigEndian.Uint16(rd[2:4])
	saltLength := int(rd[4])
	pos := 5
	if pos+saltLength > len(rd) {
		return nil, fmt.Errorf("%w: salt", ErrTruncated)
	}
	salt := append([]byte(nil), rd[pos:pos+saltLength]...)
	pos += saltLength
	if pos >= len(rd) {
		return nil, fmt.Errorf("%w: hash length", ErrTruncated)
	}
	hashLength := int(rd[pos])
	pos++
	if hashLength != sha1.Size {
		return nil, fmt.Errorf("%w: SHA-1 hash length %d", ErrNSEC3, hashLength)
	}
	if pos+hashLength > len(rd) {
		return nil, fmt.Errorf("%w: next hash", ErrTruncated)
	}
	nextHash := append([]byte(nil), rd[pos:pos+hashLength]...)
	pos += hashLength
	bitmapRaw := append([]byte(nil), rd[pos:]...)
	bitmap, err := ParseTypeBitmap(bitmapRaw)
	if err != nil {
		return nil, err
	}
	ownerHash, zoneWire, err := nsec3OwnerHash(rr, hashLength)
	if err != nil {
		return nil, err
	}
	return &NSEC3Record{
		RR:            rr,
		HashAlgorithm: hashAlgorithm,
		Flags:         flags,
		Iterations:    iterations,
		Salt:          salt,
		NextHash:      nextHash,
		Bitmap:        bitmapRaw,
		TypeBitmap:    bitmap,
		OwnerHash:     ownerHash,
		ZoneWire:      zoneWire,
	}, nil
}

// OptOut reports the NSEC3 Opt-Out flag.
func (n *NSEC3Record) OptOut() bool { return n != nil && n.Flags&0x01 != 0 }

// ParseTypeBitmap parses the RFC 4034 / RFC 5155 type bitmap encoding.
func ParseTypeBitmap(raw []byte) (*TypeBitmap, error) {
	bitmap := &TypeBitmap{Raw: append([]byte(nil), raw...)}
	pos := 0
	for pos < len(raw) {
		if pos+2 > len(raw) {
			return nil, fmt.Errorf("%w: truncated bitmap header", ErrNSEC3)
		}
		window := raw[pos]
		length := int(raw[pos+1])
		pos += 2
		if length == 0 || length > 32 {
			return nil, fmt.Errorf("%w: bitmap window %d length %d", ErrNSEC3, window, length)
		}
		if pos+length > len(raw) {
			return nil, fmt.Errorf("%w: truncated bitmap block", ErrNSEC3)
		}
		bitmap.Blocks = append(bitmap.Blocks, BitmapBlock{
			Window: window,
			Length: uint8(length),
			Data:   append([]byte(nil), raw[pos:pos+length]...),
		})
		pos += length
	}
	return bitmap, nil
}

// Contains reports whether type is present in the bitmap. Trailing zero bytes
// omitted by the encoder are treated as zero.
func (b *TypeBitmap) Contains(qtype uint16) bool {
	if b == nil {
		return false
	}
	window := uint8(qtype >> 8)
	bit := uint8(qtype & 0xff)
	byteIndex := int(bit / 8)
	mask := byte(0x80 >> (bit % 8))
	for _, block := range b.Blocks {
		if block.Window != window {
			continue
		}
		if byteIndex >= len(block.Data) {
			return false
		}
		return block.Data[byteIndex]&mask != 0
	}
	return false
}

// BitmapContainsType is a convenience parser and lookup.
func BitmapContainsType(raw []byte, qtype uint16) (bool, error) {
	bitmap, err := ParseTypeBitmap(raw)
	if err != nil {
		return false, err
	}
	return bitmap.Contains(qtype), nil
}

// NSEC3Hash computes the RFC 5155 SHA-1 NSEC3 hash. The iteration field is
// the number of additional rounds after the initial SHA(name || salt).
func NSEC3Hash(nameWire []byte, iterations uint16, salt []byte, maxIterations int) ([]byte, error) {
	limit := NormalizeNSEC3IterationLimit(maxIterations)
	if int(iterations) > limit {
		return nil, fmt.Errorf("%w: iterations %d exceeds limit %d", ErrNSEC3Iterations, iterations, limit)
	}
	name := CanonicalNameWire(nameWire)
	if len(name) == 0 || name[len(name)-1] != 0 {
		return nil, fmt.Errorf("%w: NSEC3 hash name must be absolute wire name", ErrInvalidName)
	}
	hasher := sha1.New()
	_, _ = hasher.Write(name)
	_, _ = hasher.Write(salt)
	hash := hasher.Sum(nil)
	for round := 0; round < int(iterations); round++ {
		hasher.Reset()
		_, _ = hasher.Write(hash)
		_, _ = hasher.Write(salt)
		hash = hasher.Sum(nil)
	}
	return hash, nil
}

// NormalizeNSEC3IterationLimit applies the package default when no positive limit is supplied.
func NormalizeNSEC3IterationLimit(limit int) int {
	if limit <= 0 {
		return DefaultMaxNSEC3Iterations
	}
	return limit
}

// NSEC3IntervalContains reports whether target lies in the cyclic hash gap
// represented by an NSEC3 owner/next pair. Hash order is unsigned byte order.
// For a one-record ring owner == next, every hash except the owner itself is covered.
func NSEC3IntervalContains(ownerHash, nextHash, targetHash []byte) bool {
	ownerToNext := bytes.Compare(ownerHash, nextHash)
	ownerToTarget := bytes.Compare(ownerHash, targetHash)
	targetToNext := bytes.Compare(targetHash, nextHash)

	switch {
	case ownerToNext == 0:
		return ownerToTarget != 0
	case ownerToNext < 0:
		return ownerToTarget < 0 && targetToNext < 0
	default:
		return ownerToTarget < 0 || targetToNext < 0
	}
}

// Covers reports whether this NSEC3 interval contains targetHash.
func (n *NSEC3Record) Covers(targetHash []byte) bool {
	if n == nil {
		return false
	}
	return NSEC3IntervalContains(n.OwnerHash, n.NextHash, targetHash)
}

// NXDOMAINProof is the verified RFC 5155 closest-encloser and wildcard proof.
type NXDOMAINProof struct {
	Zone                  []byte
	QName                 []byte
	ClosestEncloser       []byte
	NextCloser            []byte
	Wildcard              []byte
	ClosestEncloserRecord *NSEC3Record
	NextCloserRecord      *NSEC3Record
	WildcardRecord        *NSEC3Record
}

// NODATAProof is the verified exact-owner NSEC3 proof for a missing type.
type NODATAProof struct {
	QName  []byte
	QType  uint16
	Record *NSEC3Record
	Bitmap *TypeBitmap
}

// VerifyNXDOMAINProof validates the complete NSEC3 NXDOMAIN proof using the
// supplied signed/parsed NSEC3 records.
func VerifyNXDOMAINProof(qname, zone []byte, records []*NSEC3Record, maxIterations int) (*NXDOMAINProof, error) {
	q := CanonicalNameWire(qname)
	z := CanonicalNameWire(zone)
	if !NameInZone(q, z) {
		return nil, fmt.Errorf("%w: QNAME %s is outside zone %s", ErrNoClosestEncloser, NameToPresentation(q), NameToPresentation(z))
	}
	qLabels, err := SplitNameWire(q)
	if err != nil {
		return nil, err
	}
	zLabels, err := SplitNameWire(z)
	if err != nil {
		return nil, err
	}
	if len(qLabels) <= len(zLabels) {
		return nil, fmt.Errorf("%w: QNAME must be below the zone apex for NXDOMAIN", ErrNoClosestEncloser)
	}

	candidates, err := ancestorCandidates(q, z)
	if err != nil {
		return nil, err
	}

	var lastErr error
	for _, candidate := range candidates {
		for _, encloserRecord := range records {
			if encloserRecord == nil {
				continue
			}
			if !sameNSEC3Zone(encloserRecord, z) {
				continue
			}
			encloserHash, hashErr := NSEC3Hash(candidate, encloserRecord.Iterations, encloserRecord.Salt, maxIterations)
			if hashErr != nil {
				return nil, hashErr
			}
			if !bytes.Equal(encloserHash, encloserRecord.OwnerHash) {
				continue
			}
			proof, proofErr := buildNXDOMAINProof(q, z, candidate, encloserRecord, records, maxIterations)
			if proofErr == nil {
				return proof, nil
			}
			if isIterationError(proofErr) {
				return nil, proofErr
			}
			lastErr = proofErr
		}
	}
	if lastErr != nil {
		return nil, lastErr
	}
	return nil, fmt.Errorf("%w: no NSEC3 owner matches an ancestor of %s", ErrNoClosestEncloser, NameToPresentation(q))
}

func buildNXDOMAINProof(q, zone, closestEncloser []byte, encloserRecord *NSEC3Record, records []*NSEC3Record, maxIterations int) (*NXDOMAINProof, error) {
	qLabels, err := SplitNameWire(q)
	if err != nil {
		return nil, err
	}
	ceLabels, err := SplitNameWire(closestEncloser)
	if err != nil {
		return nil, err
	}
	if len(qLabels) <= len(ceLabels) {
		return nil, fmt.Errorf("%w: closest encloser is not an ancestor", ErrNoClosestEncloser)
	}
	childLabel := qLabels[len(qLabels)-len(ceLabels)-1]
	nextCloser, err := PrependLabel(childLabel, closestEncloser)
	if err != nil {
		return nil, err
	}
	wildcard, err := PrependLabel([]byte{'*'}, closestEncloser)
	if err != nil {
		return nil, err
	}

	group := make([]*NSEC3Record, 0, len(records))
	for _, record := range records {
		if record != nil && sameNSEC3Parameters(record, encloserRecord) && sameNSEC3Zone(record, zone) {
			group = append(group, record)
		}
	}

	nextRecord, _, err := findCoveringNSEC3(nextCloser, encloserRecord, group, maxIterations, ErrNextCloserNotCovered)
	if err != nil {
		return nil, err
	}
	wildcardRecord, _, err := findCoveringNSEC3(wildcard, encloserRecord, group, maxIterations, ErrWildcardNotCovered)
	if err != nil {
		return nil, err
	}
	return &NXDOMAINProof{
		Zone:                  append([]byte(nil), zone...),
		QName:                 append([]byte(nil), q...),
		ClosestEncloser:       append([]byte(nil), closestEncloser...),
		NextCloser:            nextCloser,
		Wildcard:              wildcard,
		ClosestEncloserRecord: encloserRecord,
		NextCloserRecord:      nextRecord,
		WildcardRecord:        wildcardRecord,
	}, nil
}

func findCoveringNSEC3(target []byte, parameters *NSEC3Record, records []*NSEC3Record, maxIterations int, notCovered error) (*NSEC3Record, []byte, error) {
	targetHash, err := NSEC3Hash(target, parameters.Iterations, parameters.Salt, maxIterations)
	if err != nil {
		return nil, nil, err
	}
	for _, record := range records {
		if record != nil && record.Covers(targetHash) {
			return record, targetHash, nil
		}
	}
	return nil, targetHash, fmt.Errorf("%w for %s hash %x", notCovered, NameToPresentation(target), targetHash)
}

// VerifyNODATAProof validates an exact-owner NSEC3 proof that qtype and CNAME are absent.
func VerifyNODATAProof(qname []byte, qtype uint16, records []*NSEC3Record, maxIterations int) (*NODATAProof, error) {
	q := CanonicalNameWire(qname)
	var matching *NSEC3Record
	for _, record := range records {
		if record == nil {
			continue
		}
		hash, err := NSEC3Hash(q, record.Iterations, record.Salt, maxIterations)
		if err != nil {
			return nil, err
		}
		if bytes.Equal(hash, record.OwnerHash) {
			matching = record
			break
		}
	}
	if matching == nil {
		return nil, fmt.Errorf("%w: %s", ErrNoMatchingNSEC3, NameToPresentation(q))
	}
	if matching.TypeBitmap == nil {
		bitmap, err := ParseTypeBitmap(matching.Bitmap)
		if err != nil {
			return nil, err
		}
		matching.TypeBitmap = bitmap
	}
	if matching.TypeBitmap.Contains(qtype) {
		return nil, fmt.Errorf("%w: %s bitmap contains type %d", ErrTypeExists, NameToPresentation(q), qtype)
	}
	if matching.TypeBitmap.Contains(TypeCNAME) {
		return nil, fmt.Errorf("%w: %s", ErrCNAMEExists, NameToPresentation(q))
	}
	return &NODATAProof{QName: q, QType: qtype, Record: matching, Bitmap: matching.TypeBitmap}, nil
}

func ancestorCandidates(q, zone []byte) ([][]byte, error) {
	var candidates [][]byte
	current, err := ParentNameWire(q)
	if err != nil {
		return nil, err
	}
	for {
		if !NameInZone(current, zone) {
			break
		}
		candidates = append(candidates, append([]byte(nil), current...))
		if bytes.Equal(current, zone) {
			break
		}
		current, err = ParentNameWire(current)
		if err != nil {
			return nil, err
		}
	}
	if len(candidates) == 0 {
		return nil, fmt.Errorf("%w: no ancestor of %s is in zone %s", ErrNoClosestEncloser, NameToPresentation(q), NameToPresentation(zone))
	}
	return candidates, nil
}

func sameNSEC3Parameters(a, b *NSEC3Record) bool {
	return a != nil && b != nil &&
		a.HashAlgorithm == b.HashAlgorithm &&
		a.Iterations == b.Iterations &&
		bytes.Equal(a.Salt, b.Salt)
}

func sameNSEC3Zone(record *NSEC3Record, zone []byte) bool {
	if record == nil {
		return false
	}
	if len(record.ZoneWire) == 0 {
		return NameInZone(record.RR.NameWire, zone)
	}
	return EqualCanonicalName(record.ZoneWire, zone)
}

func nsec3OwnerHash(rr *RR, hashLength int) ([]byte, []byte, error) {
	owner := rr.NameWire
	if len(owner) == 0 || owner[0] == 0 {
		return nil, nil, fmt.Errorf("%w: NSEC3 owner has no hash label", ErrNSEC3)
	}
	labelLength := int(owner[0])
	labelEnd := 1 + labelLength
	if labelEnd > len(owner) {
		return nil, nil, fmt.Errorf("%w: NSEC3 owner hash label truncated", ErrNSEC3)
	}
	label := owner[1:labelEnd]
	zoneWire := append([]byte(nil), owner[labelEnd:]...)
	if len(zoneWire) == 0 || zoneWire[len(zoneWire)-1] != 0 {
		return nil, nil, fmt.Errorf("%w: NSEC3 owner lacks zone root", ErrNSEC3)
	}

	if len(label) == hashLength {
		return append([]byte(nil), label...), zoneWire, nil
	}
	encodedLength := base32.StdEncoding.WithPadding(base32.NoPadding).EncodedLen(hashLength)
	if len(label) == encodedLength {
		decoded, err := base32.StdEncoding.WithPadding(base32.NoPadding).DecodeString(strings.ToUpper(string(label)))
		if err == nil && len(decoded) == hashLength {
			return decoded, zoneWire, nil
		}
	}
	hexEncodedLength := hashLength * 2
	if len(label) == hexEncodedLength {
		decoded, err := decodeHexLabel(label)
		if err == nil && len(decoded) == hashLength {
			return decoded, zoneWire, nil
		}
	}
	return nil, nil, fmt.Errorf("%w: cannot decode NSEC3 owner hash label (%d octets)", ErrNSEC3, len(label))
}

func decodeHexLabel(label []byte) ([]byte, error) {
	out := make([]byte, len(label)/2)
	for index := 0; index < len(label); index += 2 {
		high, ok1 := hexNibble(label[index])
		low, ok2 := hexNibble(label[index+1])
		if !ok1 || !ok2 {
			return nil, fmt.Errorf("invalid hex label")
		}
		out[index/2] = high<<4 | low
	}
	return out, nil
}

func hexNibble(value byte) (byte, bool) {
	switch {
	case value >= '0' && value <= '9':
		return value - '0', true
	case value >= 'a' && value <= 'f':
		return value - 'a' + 10, true
	case value >= 'A' && value <= 'F':
		return value - 'A' + 10, true
	default:
		return 0, false
	}
}

func isIterationError(err error) bool {
	return errors.Is(err, ErrNSEC3Iterations)
}
