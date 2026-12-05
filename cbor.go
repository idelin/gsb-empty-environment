package aceoscore

import (
	"encoding/binary"
	"fmt"
	"math"
	"sort"
)

// CBOR major type numbers (RFC 8949).
const (
	cborMajorUint   byte = 0
	cborMajorNegInt byte = 1
	cborMajorBytes  byte = 2
	cborMajorText   byte = 3
	cborMajorArray  byte = 4
	cborMajorMap    byte = 5
	cborMajorTag    byte = 6
	cborMajorSimple byte = 7
)

// CBORTag is a decoded CBOR tag (major type 6) together with the tagged
// value.
type CBORTag struct {
	Tag   uint64
	Value any
}

// CBORSimple is a decoded CBOR simple value other than true/false/null.
type CBORSimple struct {
	Value uint8
}

// Encoder is a minimal deterministic CBOR encoder. It only emits definite
// length items, which keeps generated messages canonical and easy to test.
type Encoder struct {
	buf []byte
}

// NewEncoder returns an empty CBOR encoder.
func NewEncoder() *Encoder {
	return &Encoder{buf: make([]byte, 0, 128)}
}

// Bytes returns the encoded CBOR bytes. The returned slice is owned by the
// encoder and remains valid until the next encoding call.
func (e *Encoder) Bytes() []byte { return e.buf }

// Reset clears the encoder buffer.
func (e *Encoder) Reset() { e.buf = e.buf[:0] }

func (e *Encoder) writeHead(major byte, n uint64) {
	switch {
	case n < 24:
		e.buf = append(e.buf, major<<5|byte(n))
	case n <= math.MaxUint8:
		e.buf = append(e.buf, major<<5|24, byte(n))
	case n <= math.MaxUint16:
		var b [2]byte
		binary.BigEndian.PutUint16(b[:], uint16(n))
		e.buf = append(e.buf, major<<5|25)
		e.buf = append(e.buf, b[0], b[1])
	case n <= math.MaxUint32:
		var b [4]byte
		binary.BigEndian.PutUint32(b[:], uint32(n))
		e.buf = append(e.buf, major<<5|26)
		e.buf = append(e.buf, b[:]...)
	default:
		var b [8]byte
		binary.BigEndian.PutUint64(b[:], n)
		e.buf = append(e.buf, major<<5|27)
		e.buf = append(e.buf, b[:]...)
	}
}

// WriteUint writes an unsigned integer.
func (e *Encoder) WriteUint(v uint64) { e.writeHead(cborMajorUint, v) }

// WriteInt writes a signed integer using the most compact CBOR encoding.
func (e *Encoder) WriteInt(v int64) {
	if v >= 0 {
		e.writeHead(cborMajorUint, uint64(v))
		return
	}
	e.writeHead(cborMajorNegInt, uint64(-v-1))
}

// WriteBytes writes a byte string.
func (e *Encoder) WriteBytes(v []byte) {
	e.writeHead(cborMajorBytes, uint64(len(v)))
	e.buf = append(e.buf, v...)
}

// WriteText writes a UTF-8 text string.
func (e *Encoder) WriteText(v string) {
	e.writeHead(cborMajorText, uint64(len(v)))
	e.buf = append(e.buf, v...)
}

// WriteArrayHead writes an array header with n elements.
func (e *Encoder) WriteArrayHead(n int) { e.writeHead(cborMajorArray, uint64(n)) }

// WriteMapHead writes a map header with n key/value pairs.
func (e *Encoder) WriteMapHead(n int) { e.writeHead(cborMajorMap, uint64(n)) }

// WriteTag writes a tag header.
func (e *Encoder) WriteTag(t uint64) { e.writeHead(cborMajorTag, t) }

// WriteNull writes the CBOR null simple value.
func (e *Encoder) WriteNull() { e.buf = append(e.buf, 0xf6) }

// WriteBool writes a CBOR boolean.
func (e *Encoder) WriteBool(v bool) {
	if v {
		e.buf = append(e.buf, 0xf5)
	} else {
		e.buf = append(e.buf, 0xf4)
	}
}

// WriteFloat64 writes a float64 using major type 7, additional info 27.
func (e *Encoder) WriteFloat64(v float64) {
	var b [8]byte
	binary.BigEndian.PutUint64(b[:], math.Float64bits(v))
	e.buf = append(e.buf, 0xfb)
	e.buf = append(e.buf, b[:]...)
}

// MarshalCBOR encodes a Go value into deterministic CBOR. Supported types are
// nil, bool, all integer kinds, float32/64, string, []byte, []any,
// map[any]any, map[uint64]any, map[int64]any, map[string]any and CBORTag.
func MarshalCBOR(v any) ([]byte, error) {
	e := NewEncoder()
	if err := e.EncodeValue(v); err != nil {
		return nil, err
	}
	return e.Bytes(), nil
}

// EncodeValue appends the CBOR encoding of v to the encoder.
func (e *Encoder) EncodeValue(v any) error {
	switch x := v.(type) {
	case nil:
		e.WriteNull()
	case bool:
		e.WriteBool(x)
	case uint:
		e.WriteUint(uint64(x))
	case uint8:
		e.WriteUint(uint64(x))
	case uint16:
		e.WriteUint(uint64(x))
	case uint32:
		e.WriteUint(uint64(x))
	case uint64:
		e.WriteUint(x)
	case uintptr:
		e.WriteUint(uint64(x))
	case int:
		e.WriteInt(int64(x))
	case int8:
		e.WriteInt(int64(x))
	case int16:
		e.WriteInt(int64(x))
	case int32:
		e.WriteInt(int64(x))
	case int64:
		e.WriteInt(x)
	case float32:
		e.WriteFloat64(float64(x))
	case float64:
		e.WriteFloat64(x)
	case string:
		e.WriteText(x)
	case []byte:
		e.WriteBytes(x)
	case CBORTag:
		e.WriteTag(x.Tag)
		if err := e.EncodeValue(x.Value); err != nil {
			return err
		}
	case []any:
		e.WriteArrayHead(len(x))
		for _, item := range x {
			if err := e.EncodeValue(item); err != nil {
				return err
			}
		}
	case map[uint64]any:
		keys := make([]uint64, 0, len(x))
		for k := range x {
			keys = append(keys, k)
		}
		sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
		e.WriteMapHead(len(x))
		for _, k := range keys {
			e.WriteUint(k)
			if err := e.EncodeValue(x[k]); err != nil {
				return err
			}
		}
	case map[int64]any:
		keys := make([]int64, 0, len(x))
		for k := range x {
			keys = append(keys, k)
		}
		sort.Slice(keys, func(i, j int) bool { return keys[i] < keys[j] })
		e.WriteMapHead(len(x))
		for _, k := range keys {
			e.WriteInt(k)
			if err := e.EncodeValue(x[k]); err != nil {
				return err
			}
		}
	case map[string]any:
		keys := make([]string, 0, len(x))
		for k := range x {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		e.WriteMapHead(len(x))
		for _, k := range keys {
			e.WriteText(k)
			if err := e.EncodeValue(x[k]); err != nil {
				return err
			}
		}
	case map[any]any:
		return e.encodeAnyMap(x)
	default:
		return fmt.Errorf("aceoscore: unsupported CBOR value type %T", v)
	}
	return nil
}

type cborSortKey struct {
	rank   int // 0 = integer, 1 = text string, 2 = byte string
	signed bool
	u      uint64
	i      int64
	text   string
	value  any
}

func (e *Encoder) encodeAnyMap(m map[any]any) error {
	keys := make([]cborSortKey, 0, len(m))
	for k, v := range m {
		sk := cborSortKey{value: v}
		switch kk := k.(type) {
		case uint64:
			sk.rank, sk.u = 0, kk
		case uint:
			sk.rank, sk.u = 0, uint64(kk)
		case int64:
			sk.rank, sk.signed, sk.i = 0, true, kk
		case int:
			sk.rank, sk.signed, sk.i = 0, true, int64(kk)
		case string:
			sk.rank, sk.text = 1, kk
		case []byte:
			sk.rank, sk.text = 2, string(kk)
		default:
			return fmt.Errorf("aceoscore: unsupported CBOR map key type %T", k)
		}
		keys = append(keys, sk)
	}
	sort.Slice(keys, func(i, j int) bool {
		a, b := keys[i], keys[j]
		if a.rank != b.rank {
			return a.rank < b.rank
		}
		if a.rank == 1 || a.rank == 2 {
			return a.text < b.text
		}
		// Numeric ordering across signed/unsigned keys.
		an := cborNumericKey(a)
		bn := cborNumericKey(b)
		return an < bn
	})
	e.WriteMapHead(len(keys))
	for _, k := range keys {
		switch k.rank {
		case 0:
			if k.signed {
				e.WriteInt(k.i)
			} else {
				e.WriteUint(k.u)
			}
		case 1:
			e.WriteText(k.text)
		case 2:
			e.WriteBytes([]byte(k.text))
		}
		if err := e.EncodeValue(k.value); err != nil {
			return err
		}
	}
	return nil
}

func cborNumericKey(k cborSortKey) int64 {
	if k.signed {
		return k.i
	}
	if k.u > math.MaxInt64 {
		// Keys this large do not occur in CWT/ACE maps; order them after all
		// signed values via saturation.
		return math.MaxInt64
	}
	return int64(k.u)
}

// Decoder is a pull-style CBOR decoder over a byte slice.
type Decoder struct {
	data []byte
	pos  int
}

// NewDecoder creates a decoder for data.
func NewDecoder(data []byte) *Decoder { return &Decoder{data: data} }

// Remaining reports the number of unconsumed bytes.
func (d *Decoder) Remaining() int { return len(d.data) - d.pos }

func (d *Decoder) readByte() (byte, error) {
	if d.pos >= len(d.data) {
		return 0, fmt.Errorf("aceoscore: CBOR truncation at offset %d", d.pos)
	}
	b := d.data[d.pos]
	d.pos++
	return b, nil
}

func (d *Decoder) readBytes(n int) ([]byte, error) {
	if n < 0 || d.pos+n > len(d.data) {
		return nil, fmt.Errorf("aceoscore: CBOR truncation reading %d bytes at offset %d", n, d.pos)
	}
	out := d.data[d.pos : d.pos+n]
	d.pos += n
	return out, nil
}

func (d *Decoder) readHead() (major byte, info byte, err error) {
	b, err := d.readByte()
	if err != nil {
		return 0, 0, err
	}
	return b >> 5, b & 0x1f, nil
}

func (d *Decoder) readArg(info byte) (uint64, error) {
	switch {
	case info < 24:
		return uint64(info), nil
	case info == 24:
		b, err := d.readByte()
		return uint64(b), err
	case info == 25:
		b, err := d.readBytes(2)
		if err != nil {
			return 0, err
		}
		return uint64(binary.BigEndian.Uint16(b)), nil
	case info == 26:
		b, err := d.readBytes(4)
		if err != nil {
			return 0, err
		}
		return uint64(binary.BigEndian.Uint32(b)), nil
	case info == 27:
		b, err := d.readBytes(8)
		if err != nil {
			return 0, err
		}
		return binary.BigEndian.Uint64(b), nil
	case info == 31:
		return 0, fmt.Errorf("aceoscore: indefinite-length CBOR items are not supported")
	default:
		return 0, fmt.Errorf("aceoscore: invalid CBOR additional info %d", info)
	}
}

// Decode decodes one CBOR data item and returns the generic Go value.
// Integers decode as uint64 (non-negative) or int64 (negative); maps as
// map[any]any; arrays as []any; byte strings as []byte; text as string.
func (d *Decoder) Decode() (any, error) {
	major, info, err := d.readHead()
	if err != nil {
		return nil, err
	}
	// Major type 7 carries simple values and floats whose additional info
	// encodes the payload width directly; readArg would otherwise consume the
	// float bytes twice.
	if major == cborMajorSimple {
		return d.decodeSimple(info)
	}
	arg, err := d.readArg(info)
	if err != nil {
		return nil, err
	}
	switch major {
	case cborMajorUint:
		return arg, nil
	case cborMajorNegInt:
		if arg > math.MaxInt64 {
			return nil, fmt.Errorf("aceoscore: negative CBOR integer out of range")
		}
		return -1 - int64(arg), nil
	case cborMajorBytes:
		return d.readBytes(int(arg))
	case cborMajorText:
		b, err := d.readBytes(int(arg))
		if err != nil {
			return nil, err
		}
		return string(b), nil
	case cborMajorArray:
		arr := make([]any, 0, arg)
		for i := uint64(0); i < arg; i++ {
			v, err := d.Decode()
			if err != nil {
				return nil, err
			}
			arr = append(arr, v)
		}
		return arr, nil
	case cborMajorMap:
		m := make(map[any]any, arg)
		for i := uint64(0); i < arg; i++ {
			k, err := d.Decode()
			if err != nil {
				return nil, err
			}
			v, err := d.Decode()
			if err != nil {
				return nil, err
			}
			m[k] = v
		}
		return m, nil
	case cborMajorTag:
		v, err := d.Decode()
		if err != nil {
			return nil, err
		}
		return CBORTag{Tag: arg, Value: v}, nil
	default:
		return nil, fmt.Errorf("aceoscore: unsupported CBOR major type %d", major)
	}
}

// decodeSimple decodes major type 7 items (simple values and floats).
func (d *Decoder) decodeSimple(info byte) (any, error) {
	switch info {
	case 20:
		return false, nil
	case 21:
		return true, nil
	case 22, 23:
		return nil, nil
	case 24:
		b, err := d.readByte()
		if err != nil {
			return nil, err
		}
		return CBORSimple{Value: b}, nil
	case 25:
		b, err := d.readBytes(2)
		if err != nil {
			return nil, err
		}
		return decodeFloat16(binary.BigEndian.Uint16(b)), nil
	case 26:
		b, err := d.readBytes(4)
		if err != nil {
			return nil, err
		}
		return float64(math.Float32frombits(binary.BigEndian.Uint32(b))), nil
	case 27:
		b, err := d.readBytes(8)
		if err != nil {
			return nil, err
		}
		return math.Float64frombits(binary.BigEndian.Uint64(b)), nil
	case 31:
		return nil, fmt.Errorf("aceoscore: indefinite-length break/simple value is not supported")
	default:
		if info < 24 {
			return CBORSimple{Value: info}, nil
		}
		return nil, fmt.Errorf("aceoscore: invalid simple/float additional info %d", info)
	}
}

// DecodeCBOR decodes a single CBOR item from data.
func DecodeCBOR(data []byte) (any, error) {
	d := NewDecoder(data)
	v, err := d.Decode()
	if err != nil {
		return nil, err
	}
	if d.Remaining() != 0 {
		return nil, fmt.Errorf("aceoscore: %d trailing CBOR bytes after top-level item", d.Remaining())
	}
	return v, nil
}

// decodeFloat16 converts an IEEE 754 half-precision bit pattern to float64.
func decodeFloat16(h uint16) float64 {
	sign := uint32(h>>15) & 1
	exp := uint32(h>>10) & 0x1f
	mant := uint32(h) & 0x3ff
	var bits uint32
	switch {
	case exp == 0:
		// Subnormal or zero.
		if mant == 0 {
			bits = sign << 31
		} else {
			// Normalize the subnormal mantissa.
			e := uint32(127 - 15 + 1)
			for mant&0x400 == 0 {
				mant <<= 1
				e--
			}
			mant &= 0x3ff
			bits = (sign << 31) | (e << 23) | (mant << 13)
		}
	case exp == 0x1f:
		// Infinity or NaN.
		bits = (sign << 31) | (0xff << 23) | (mant << 13)
	default:
		bits = (sign << 31) | ((exp + (127 - 15)) << 23) | (mant << 13)
	}
	return float64(math.Float32frombits(bits))
}

// --- typed map access helpers ------------------------------------------------

func asMap(v any) (map[any]any, error) {
	m, ok := v.(map[any]any)
	if !ok {
		return nil, fmt.Errorf("aceoscore: expected CBOR map, got %T", v)
	}
	return m, nil
}

func mapGet(m map[any]any, key any) (any, bool) {
	v, ok := m[key]
	return v, ok
}

// mapGetUint looks up an unsigned-integer CBOR map key. Decoded integer keys
// are uint64; signed keys are matched defensively.
func mapGetUint(m map[any]any, key uint64) (any, bool) {
	if v, ok := m[key]; ok {
		return v, true
	}
	if v, ok := m[int64(key)]; ok && key <= math.MaxInt64 {
		return v, true
	}
	return nil, false
}

func mapGetStringKey(m map[any]any, key string) (any, bool) {
	v, ok := m[key]
	return v, ok
}

func toUint64(v any) (uint64, bool) {
	switch x := v.(type) {
	case uint64:
		return x, true
	case uint:
		return uint64(x), true
	case uint8:
		return uint64(x), true
	case uint16:
		return uint64(x), true
	case uint32:
		return uint64(x), true
	case int64:
		if x >= 0 {
			return uint64(x), true
		}
	case int:
		if x >= 0 {
			return uint64(x), true
		}
	case float64:
		if x >= 0 && x == math.Trunc(x) && x <= math.MaxUint64 {
			return uint64(x), true
		}
	case float32:
		f := float64(x)
		if f >= 0 && f == math.Trunc(f) && f <= math.MaxUint64 {
			return uint64(f), true
		}
	}
	return 0, false
}

func toInt64(v any) (int64, bool) {
	switch x := v.(type) {
	case int64:
		return x, true
	case int:
		return int64(x), true
	case uint64:
		if x <= math.MaxInt64 {
			return int64(x), true
		}
	case uint:
		if uint64(x) <= math.MaxInt64 {
			return int64(x), true
		}
	case float64:
		if x == math.Trunc(x) && x >= math.MinInt64 && x <= math.MaxInt64 {
			return int64(x), true
		}
	}
	return 0, false
}

func toBytes(v any) ([]byte, bool) {
	b, ok := v.([]byte)
	return b, ok
}

func toString(v any) (string, bool) {
	s, ok := v.(string)
	return s, ok
}

func toStringList(v any) ([]string, bool) {
	switch x := v.(type) {
	case string:
		return []string{x}, true
	case []byte:
		return []string{string(x)}, true
	case []any:
		out := make([]string, 0, len(x))
		for _, item := range x {
			s, ok := toString(item)
			if !ok {
				if b, ok := toBytes(item); ok {
					s = string(b)
				} else {
					return nil, false
				}
			}
			out = append(out, s)
		}
		return out, true
	}
	return nil, false
}
