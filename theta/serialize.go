package theta

import (
	"encoding/binary"
	"errors"
	"fmt"
	"hash/crc32"
	"math"
)

// Wire format (little-endian, compact Theta compact-style layout):
//
//	Offset  Size  Field
//	0       4     magic = "THT1"
//	4       1     format version (currently 1)
//	5       1     flags (bit 0: sampling/theta<1; bit 1: entries sorted)
//	6       1     lgK
//	7       1     reserved (zero)
//	8       8     seed (uint64)
//	16      8     thetaHash (uint64 cutoff; domainMax means theta = 1)
//	24      8     theta (float64 bits, cached Unit(thetaHash))
//	32      4     retained entry count m (uint32)
//	36      8*m   retained hashes, sorted ascending uint64
//	36+8*m  4     CRC32-IEEE over all preceding bytes (little-endian)
//
// The layout mirrors the Apache DataSketches compact Theta wire conventions
// (fixed header carrying version/flags/seed fingerprint/lgK/theta/count
// followed by a contiguous array of 64-bit hash entries); the magic and
// version bytes make the format self-describing and safely evolvable.
const (
	wireMagic0       = 'T'
	wireMagic1       = 'H'
	wireMagic2       = 'T'
	wireMagic3       = '1'
	wireVersion byte = 1

	flagSampling byte = 1 << 0
	flagSorted   byte = 1 << 1

	wireHeaderSize = 36
	wireCRCsSize   = 4
)

// ErrInvalidFormat is returned when serialized bytes are not a valid Theta
// sketch image.
var ErrInvalidFormat = errors.New("theta: invalid serialized sketch format")

// MarshalBinary implements encoding.BinaryMarshaler and returns the compact
// binary representation of the sketch.
func (s *Sketch) MarshalBinary() ([]byte, error) {
	m := len(s.heap)
	if s.lgK < MinLGK || s.lgK > MaxLGK {
		return nil, fmt.Errorf("%w: lgK %d out of range", ErrInvalidFormat, s.lgK)
	}
	if m > 1<<MaxLGK {
		return nil, fmt.Errorf("%w: entry count %d exceeds capacity", ErrInvalidFormat, m)
	}

	payloadSize := wireHeaderSize + 8*m
	buf := make([]byte, payloadSize+wireCRCsSize)
	buf[0] = wireMagic0
	buf[1] = wireMagic1
	buf[2] = wireMagic2
	buf[3] = wireMagic3
	buf[4] = wireVersion

	var flags byte = flagSorted
	if s.theta < 1.0 {
		flags |= flagSampling
	}
	buf[5] = flags
	buf[6] = byte(s.lgK)
	buf[7] = 0

	binary.LittleEndian.PutUint64(buf[8:16], s.seed)
	binary.LittleEndian.PutUint64(buf[16:24], s.thetaHash)
	binary.LittleEndian.PutUint64(buf[24:32], math.Float64bits(s.theta))
	binary.LittleEndian.PutUint32(buf[32:36], uint32(m))

	entries := s.SortedEntries()
	for i, h := range entries {
		binary.LittleEndian.PutUint64(buf[wireHeaderSize+8*i:], h)
	}
	binary.LittleEndian.PutUint32(buf[payloadSize:], crc32.ChecksumIEEE(buf[:payloadSize]))
	return buf, nil
}

// UnmarshalBinary implements encoding.BinaryUnmarshaler by replacing the
// receiver's state with the decoded sketch.
func (s *Sketch) UnmarshalBinary(data []byte) error {
	loaded, err := Deserialize(data)
	if err != nil {
		return err
	}
	*s = *loaded
	return nil
}

// Serialize returns the compact binary representation of s.
func Serialize(s *Sketch) ([]byte, error) {
	if s == nil {
		return nil, fmt.Errorf("%w: nil sketch", ErrInvalidFormat)
	}
	return s.MarshalBinary()
}

// Deserialize parses a sketch produced by MarshalBinary or Serialize.
func Deserialize(data []byte) (*Sketch, error) {
	if len(data) < wireHeaderSize {
		return nil, fmt.Errorf("%w: truncated header (%d bytes)", ErrInvalidFormat, len(data))
	}
	if data[0] != wireMagic0 || data[1] != wireMagic1 || data[2] != wireMagic2 || data[3] != wireMagic3 {
		return nil, fmt.Errorf("%w: bad magic", ErrInvalidFormat)
	}
	if data[4] != wireVersion {
		return nil, fmt.Errorf("%w: unsupported version %d", ErrInvalidFormat, data[4])
	}
	lgK := int(data[6])
	if lgK < MinLGK || lgK > MaxLGK {
		return nil, fmt.Errorf("%w: lgK %d out of range", ErrInvalidFormat, lgK)
	}
	seed := binary.LittleEndian.Uint64(data[8:16])
	thetaHash := binary.LittleEndian.Uint64(data[16:24])
	theta := math.Float64frombits(binary.LittleEndian.Uint64(data[24:32]))
	m := int(binary.LittleEndian.Uint32(data[32:36]))

	payloadSize := wireHeaderSize + 8*m
	expected := payloadSize + wireCRCsSize
	if len(data) != expected {
		return nil, fmt.Errorf("%w: length %d does not match header count %d (want %d)",
			ErrInvalidFormat, len(data), m, expected)
	}
	wantCRC := binary.LittleEndian.Uint32(data[payloadSize:])
	if gotCRC := crc32.ChecksumIEEE(data[:payloadSize]); gotCRC != wantCRC {
		return nil, fmt.Errorf("%w: CRC32 mismatch (image corrupted or truncated)", ErrInvalidFormat)
	}
	if math.IsNaN(theta) || theta < 0 || theta > 1 {
		return nil, fmt.Errorf("%w: theta %v out of range", ErrInvalidFormat, theta)
	}
	if got := Unit(thetaHash); math.Abs(got-theta) > 1e-12 {
		return nil, fmt.Errorf("%w: theta %.17g inconsistent with thetaHash %d (%.17g)",
			ErrInvalidFormat, theta, thetaHash, got)
	}

	entries := make([]uint64, m)
	prev := uint64(0)
	for i := 0; i < m; i++ {
		h := binary.LittleEndian.Uint64(data[wireHeaderSize+8*i : wireHeaderSize+8*(i+1)])
		entries[i] = h
		if i > 0 {
			if h <= prev {
				return nil, fmt.Errorf("%w: entries are not strictly sorted/unique at index %d",
					ErrInvalidFormat, i)
			}
		}
		prev = h
	}

	s := New(lgK, WithSeed(seed))
	s.hash = Hash64
	s.rebuildFromEntries(entries, thetaHash)
	return s, nil
}
