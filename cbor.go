package edhoc

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"math"
	"sort"
	"unicode/utf8"
)

// CBORKind identifies the deterministic CBOR subset used by EDHOC.
type CBORKind uint8

const (
	CBORInt CBORKind = iota
	CBORBytes
	CBORText
	CBORArray
	CBORMap
	CBORBool
	CBORNull
)

// MapEntry is one entry of a decoded CBOR map. KeyRaw preserves the exact
// deterministic encoding of Key and is also used for canonical-order checks.
type MapEntry struct {
	Key    *Value
	Value  *Value
	KeyRaw []byte
}

// Value is a deterministic-CBOR value. Raw is the exact input encoding for
// decoded values. EncodeDeterministic always re-encodes from the semantic
// fields, so callers cannot accidentally inject non-canonical bytes.
type Value struct {
	Kind  CBORKind
	Int   int64
	Bytes []byte
	Text  string
	Bool  bool
	Array []*Value
	Map   []MapEntry
	Raw   []byte
}

func IntValue(v int64) *Value             { return &Value{Kind: CBORInt, Int: v} }
func BytesValue(v []byte) *Value          { return &Value{Kind: CBORBytes, Bytes: append([]byte(nil), v...)} }
func TextValue(v string) *Value           { return &Value{Kind: CBORText, Text: v} }
func BoolValue(v bool) *Value             { return &Value{Kind: CBORBool, Bool: v} }
func NullValue() *Value                   { return &Value{Kind: CBORNull} }
func ArrayValue(values ...*Value) *Value  { return &Value{Kind: CBORArray, Array: values} }
func MapValue(entries ...MapEntry) *Value { return &Value{Kind: CBORMap, Map: entries} }

const (
	maxCBORDepth    = 32
	maxCBORElements = 10000
)

// DecodeCBOR decodes exactly one deterministic CBOR data item. Trailing bytes
// are rejected.
func DecodeCBOR(data []byte) (*Value, error) {
	off := 0
	v, err := parseCBORItem(data, &off, 0)
	if err != nil {
		return nil, err
	}
	if off != len(data) {
		return nil, fmt.Errorf("%w: trailing bytes after CBOR item", ErrNonCanonicalCBOR)
	}
	return v, nil
}

// DecodeDeterministic is an explicit alias for DecodeCBOR.
func DecodeDeterministic(data []byte) (*Value, error) { return DecodeCBOR(data) }

// DecodeCBORSequence decodes a CBOR sequence and requires every item to be
// deterministic. An empty sequence is valid; the caller decides whether the
// protocol requires at least one item.
func DecodeCBORSequence(data []byte) ([]*Value, error) {
	var values []*Value
	off := 0
	for off < len(data) {
		v, err := parseCBORItem(data, &off, 0)
		if err != nil {
			return nil, err
		}
		values = append(values, v)
		if len(values) > maxCBORElements {
			return nil, fmt.Errorf("%w: too many CBOR sequence items", ErrNonCanonicalCBOR)
		}
	}
	return values, nil
}

// EncodeCBOR encodes one value using deterministic CBOR.
func EncodeCBOR(v *Value) ([]byte, error) { return encodeCBORValue(v, 0) }

// EncodeDeterministic is an explicit alias for EncodeCBOR.
func EncodeDeterministic(v *Value) ([]byte, error) { return EncodeCBOR(v) }

// EncodeCBORSequence concatenates deterministic encodings.
func EncodeCBORSequence(values ...*Value) ([]byte, error) {
	var out []byte
	for _, v := range values {
		b, err := encodeCBORValue(v, 0)
		if err != nil {
			return nil, err
		}
		out = append(out, b...)
	}
	return out, nil
}

func parseCBORItem(data []byte, off *int, depth int) (*Value, error) {
	if depth > maxCBORDepth {
		return nil, fmt.Errorf("%w: CBOR nesting too deep", ErrNonCanonicalCBOR)
	}
	if *off >= len(data) {
		return nil, fmt.Errorf("%w: truncated CBOR item", ErrMalformedCBOR)
	}
	start := *off
	header := data[*off]
	*off++
	major := header >> 5
	ai := header & 0x1f
	if ai == 31 {
		return nil, fmt.Errorf("%w: indefinite-length or reserved encoding", ErrNonCanonicalCBOR)
	}

	if major == 7 {
		v := &Value{}
		switch ai {
		case 20:
			v.Kind = CBORBool
			v.Bool = false
		case 21:
			v.Kind = CBORBool
			v.Bool = true
		case 22:
			v.Kind = CBORNull
		default:
			return nil, fmt.Errorf("%w: unsupported CBOR simple value or float", ErrNonCanonicalCBOR)
		}
		v.Raw = append([]byte(nil), data[start:*off]...)
		return v, nil
	}

	arg, err := readCBORArgument(data, off, ai)
	if err != nil {
		return nil, err
	}

	v := &Value{}
	switch major {
	case 0:
		if arg > math.MaxInt64 {
			return nil, fmt.Errorf("%w: positive integer out of range", ErrMalformedCBOR)
		}
		v.Kind = CBORInt
		v.Int = int64(arg)
	case 1:
		if arg > math.MaxInt64 {
			return nil, fmt.Errorf("%w: negative integer out of range", ErrMalformedCBOR)
		}
		v.Kind = CBORInt
		v.Int = -1 - int64(arg)
	case 2:
		if arg > uint64(len(data)-*off) {
			return nil, fmt.Errorf("%w: truncated byte string", ErrMalformedCBOR)
		}
		v.Kind = CBORBytes
		v.Bytes = append([]byte(nil), data[*off:*off+int(arg)]...)
		*off += int(arg)
	case 3:
		if arg > uint64(len(data)-*off) {
			return nil, fmt.Errorf("%w: truncated text string", ErrMalformedCBOR)
		}
		s := data[*off : *off+int(arg)]
		if !utf8.Valid(s) {
			return nil, fmt.Errorf("%w: invalid UTF-8 text string", ErrMalformedCBOR)
		}
		v.Kind = CBORText
		v.Text = string(s)
		*off += int(arg)
	case 4:
		if arg > maxCBORElements {
			return nil, fmt.Errorf("%w: CBOR array too large", ErrNonCanonicalCBOR)
		}
		v.Kind = CBORArray
		v.Array = make([]*Value, 0, int(arg))
		for i := uint64(0); i < arg; i++ {
			child, err := parseCBORItem(data, off, depth+1)
			if err != nil {
				return nil, err
			}
			v.Array = append(v.Array, child)
		}
	case 5:
		if arg > maxCBORElements {
			return nil, fmt.Errorf("%w: CBOR map too large", ErrNonCanonicalCBOR)
		}
		v.Kind = CBORMap
		v.Map = make([]MapEntry, 0, int(arg))
		var prevKey []byte
		havePrev := false
		seen := make(map[string]struct{}, int(arg))
		for i := uint64(0); i < arg; i++ {
			keyStart := *off
			key, err := parseCBORItem(data, off, depth+1)
			if err != nil {
				return nil, err
			}
			keyRaw := append([]byte(nil), data[keyStart:*off]...)
			if havePrev {
				if canonicalKeyOrder(keyRaw, prevKey) <= 0 {
					return nil, fmt.Errorf("%w: map keys not in canonical order or duplicated", ErrNonCanonicalCBOR)
				}
			}
			if _, ok := seen[string(keyRaw)]; ok {
				return nil, fmt.Errorf("%w: duplicate map key", ErrNonCanonicalCBOR)
			}
			seen[string(keyRaw)] = struct{}{}
			prevKey = keyRaw
			havePrev = true

			val, err := parseCBORItem(data, off, depth+1)
			if err != nil {
				return nil, err
			}
			v.Map = append(v.Map, MapEntry{Key: key, Value: val, KeyRaw: keyRaw})
		}
	case 6:
		return nil, fmt.Errorf("%w: CBOR tags are not supported", ErrNonCanonicalCBOR)
	default:
		return nil, fmt.Errorf("%w: unsupported CBOR major type", ErrNonCanonicalCBOR)
	}
	v.Raw = append([]byte(nil), data[start:*off]...)
	return v, nil
}

func readCBORArgument(data []byte, off *int, ai byte) (uint64, error) {
	switch ai {
	case 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23:
		return uint64(ai), nil
	case 24:
		if *off >= len(data) {
			return 0, fmt.Errorf("%w: truncated CBOR argument", ErrMalformedCBOR)
		}
		v := data[*off]
		*off++
		if v < 24 {
			return 0, fmt.Errorf("%w: non-shortest CBOR integer/length encoding", ErrNonCanonicalCBOR)
		}
		return uint64(v), nil
	case 25:
		if *off+2 > len(data) {
			return 0, fmt.Errorf("%w: truncated CBOR argument", ErrMalformedCBOR)
		}
		v := binary.BigEndian.Uint16(data[*off : *off+2])
		*off += 2
		if v < 256 {
			return 0, fmt.Errorf("%w: non-shortest CBOR integer/length encoding", ErrNonCanonicalCBOR)
		}
		return uint64(v), nil
	case 26:
		if *off+4 > len(data) {
			return 0, fmt.Errorf("%w: truncated CBOR argument", ErrMalformedCBOR)
		}
		v := binary.BigEndian.Uint32(data[*off : *off+4])
		*off += 4
		if v < 65536 {
			return 0, fmt.Errorf("%w: non-shortest CBOR integer/length encoding", ErrNonCanonicalCBOR)
		}
		return uint64(v), nil
	case 27:
		if *off+8 > len(data) {
			return 0, fmt.Errorf("%w: truncated CBOR argument", ErrMalformedCBOR)
		}
		v := binary.BigEndian.Uint64(data[*off : *off+8])
		*off += 8
		if v < 1<<32 {
			return 0, fmt.Errorf("%w: non-shortest CBOR integer/length encoding", ErrNonCanonicalCBOR)
		}
		return v, nil
	default:
		return 0, fmt.Errorf("%w: invalid CBOR additional information", ErrNonCanonicalCBOR)
	}
}

func encodeCBORValue(v *Value, depth int) ([]byte, error) {
	if v == nil {
		return nil, fmt.Errorf("%w: nil CBOR value", ErrMalformedCBOR)
	}
	if depth > maxCBORDepth {
		return nil, fmt.Errorf("%w: CBOR nesting too deep", ErrNonCanonicalCBOR)
	}
	switch v.Kind {
	case CBORInt:
		return encodeCBORInt(v.Int), nil
	case CBORBytes:
		return appendCBORBytes(encodeCBORLength(2, uint64(len(v.Bytes))), v.Bytes), nil
	case CBORText:
		if !utf8.ValidString(v.Text) {
			return nil, fmt.Errorf("%w: invalid UTF-8 text string", ErrMalformedCBOR)
		}
		return appendCBORBytes(encodeCBORLength(3, uint64(len(v.Text))), []byte(v.Text)), nil
	case CBORArray:
		out := encodeCBORLength(4, uint64(len(v.Array)))
		for _, child := range v.Array {
			b, err := encodeCBORValue(child, depth+1)
			if err != nil {
				return nil, err
			}
			out = append(out, b...)
		}
		return out, nil
	case CBORMap:
		type encodedEntry struct {
			key []byte
			val []byte
		}
		entries := make([]encodedEntry, 0, len(v.Map))
		seen := make(map[string]struct{}, len(v.Map))
		for _, entry := range v.Map {
			key, err := encodeCBORValue(entry.Key, depth+1)
			if err != nil {
				return nil, err
			}
			if _, ok := seen[string(key)]; ok {
				return nil, fmt.Errorf("%w: duplicate map key", ErrNonCanonicalCBOR)
			}
			seen[string(key)] = struct{}{}
			val, err := encodeCBORValue(entry.Value, depth+1)
			if err != nil {
				return nil, err
			}
			entries = append(entries, encodedEntry{key: key, val: val})
		}
		sort.Slice(entries, func(i, j int) bool {
			return canonicalKeyOrder(entries[i].key, entries[j].key) < 0
		})
		out := encodeCBORLength(5, uint64(len(entries)))
		for _, entry := range entries {
			out = append(out, entry.key...)
			out = append(out, entry.val...)
		}
		return out, nil
	case CBORBool:
		if v.Bool {
			return []byte{0xf5}, nil
		}
		return []byte{0xf4}, nil
	case CBORNull:
		return []byte{0xf6}, nil
	default:
		return nil, fmt.Errorf("%w: unsupported CBOR kind", ErrMalformedCBOR)
	}
}

func encodeCBORInt(n int64) []byte {
	if n >= 0 {
		return encodeCBORLength(0, uint64(n))
	}
	// -1-n cannot overflow for n == math.MinInt64 because n+1 is representable.
	return encodeCBORLength(1, uint64(-(n + 1)))
}

func encodeCBORLength(major byte, n uint64) []byte {
	prefix := major << 5
	switch {
	case n <= 23:
		return []byte{prefix | byte(n)}
	case n <= math.MaxUint8:
		return []byte{prefix | 24, byte(n)}
	case n <= math.MaxUint16:
		return []byte{prefix | 25, byte(n >> 8), byte(n)}
	case n <= math.MaxUint32:
		return []byte{prefix | 26, byte(n >> 24), byte(n >> 16), byte(n >> 8), byte(n)}
	default:
		out := []byte{prefix | 27}
		for shift := 56; shift >= 0; shift -= 8 {
			out = append(out, byte(n>>uint(shift)))
		}
		return out
	}
}

func appendCBORBytes(prefix, data []byte) []byte {
	out := make([]byte, 0, len(prefix)+len(data))
	out = append(out, prefix...)
	out = append(out, data...)
	return out
}

// canonicalKeyOrder implements RFC 8949 Section 4.2.1 deterministic map key
// ordering: bytewise lexicographic comparison of the encoded keys. This is
// not the optional length-first ordering from Section 4.2.3.
func canonicalKeyOrder(a, b []byte) int {
	return bytes.Compare(a, b)
}

// ValueFromInt is a convenience helper for tests and host integrations.
func ValueFromInt(v int64) *Value { return IntValue(v) }

// MapEntryFor constructs a map entry.
func MapEntryFor(key, value *Value) MapEntry {
	raw, _ := encodeCBORValue(key, 0)
	return MapEntry{Key: key, Value: value, KeyRaw: raw}
}

// Equal reports semantic equality for decoded/test values.
func (v *Value) Equal(other *Value) bool {
	if v == nil || other == nil {
		return v == other
	}
	if v.Kind != other.Kind {
		return false
	}
	switch v.Kind {
	case CBORInt:
		return v.Int == other.Int
	case CBORBytes:
		return bytes.Equal(v.Bytes, other.Bytes)
	case CBORText:
		return v.Text == other.Text
	case CBORBool:
		return v.Bool == other.Bool
	case CBORNull:
		return true
	case CBORArray:
		if len(v.Array) != len(other.Array) {
			return false
		}
		for i := range v.Array {
			if !v.Array[i].Equal(other.Array[i]) {
				return false
			}
		}
		return true
	case CBORMap:
		if len(v.Map) != len(other.Map) {
			return false
		}
		for i := range v.Map {
			if !v.Map[i].Key.Equal(other.Map[i].Key) || !v.Map[i].Value.Equal(other.Map[i].Value) {
				return false
			}
		}
		return true
	default:
		return false
	}
}

// DecodeMapInt returns a map entry for an integer key.
func DecodeMapInt(v *Value, key int64) (*Value, bool) {
	if v == nil || v.Kind != CBORMap {
		return nil, false
	}
	for _, entry := range v.Map {
		if entry.Key.Kind == CBORInt && entry.Key.Int == key {
			return entry.Value, true
		}
	}
	return nil, false
}
