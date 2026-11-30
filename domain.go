package ebpfverify

import (
	"errors"
	"fmt"
	"math"
	"math/bits"
)

// ErrEmptyDomain is returned when two constraints have no concrete value in
// common.
var ErrEmptyDomain = errors.New("ebpfverify: empty scalar domain")

const (
	u32Mask = uint64(math.MaxUint32)
	u32Mod  = uint64(1) << 32
	sign64  = uint64(1) << 63
	sign32  = uint32(1) << 31
)

// Tnum is a three-valued bit mask. Every concrete value v represented by t
// satisfies v&t.Mask == t.Value. Bits in Mask are unknown; bits outside Mask
// are fixed by Value.
type Tnum struct {
	Value uint64
	Mask  uint64
}

// NewTnum constructs and validates a three-valued bit mask.
func NewTnum(value, mask uint64) (Tnum, error) {
	if value&mask != 0 {
		return Tnum{}, ErrEmptyDomain
	}
	return Tnum{Value: value, Mask: mask}, nil
}

// ExactTnum returns the singleton bit mask for v.
func ExactTnum(v uint64) Tnum {
	return Tnum{Value: v}
}

// UnknownTnum is the full-width unknown bit mask.
func UnknownTnum() Tnum {
	return Tnum{Mask: math.MaxUint64}
}

// Contains reports whether v is allowed by t.
func (t Tnum) Contains(v uint64) bool {
	return v&^t.Mask == t.Value
}

// Exact returns the singleton value, if t describes exactly one value.
func (t Tnum) Exact() (uint64, bool) {
	if t.Mask == 0 && t.Value&t.Mask == 0 {
		return t.Value, true
	}
	return 0, false
}

func (t Tnum) fixedZero() uint64 {
	return ^(t.Value | t.Mask)
}

// U64Range, S64Range, U32Range and S32Range are closed intervals.
type U64Range struct {
	Min uint64
	Max uint64
}

type S64Range struct {
	Min int64
	Max int64
}

type U32Range struct {
	Min uint32
	Max uint32
}

type S32Range struct {
	Min int32
	Max int32
}

func fullU64Range() U64Range {
	return U64Range{Min: 0, Max: math.MaxUint64}
}

func fullS64Range() S64Range {
	return S64Range{Min: math.MinInt64, Max: math.MaxInt64}
}

func fullU32Range() U32Range {
	return U32Range{Min: 0, Max: math.MaxUint32}
}

func fullS32Range() S32Range {
	return S32Range{Min: math.MinInt32, Max: math.MaxInt32}
}

// Scalar is a reduced product of a tnum and four interval views of the same
// 64-bit concrete value. U32/S32 describe the low 32 bits. For ALU32 results
// U64/S64 also describe the zero-extended 32-bit value.
//
// The zero Scalar is empty. Use ScalarUnknown, ScalarConst64 or NewScalar to
// create a valid scalar. SpecMasked records that the value has passed through
// a Spectre-v1 style power-of-two mask before being added to a pointer.
// CompileConst distinguishes a literal/constant-only value from a singleton
// that happened to be isolated by a branch.
type Scalar struct {
	TNUM         Tnum
	U64          U64Range
	S64          S64Range
	U32          U32Range
	S32          S32Range
	SpecMasked   bool
	CompileConst bool
}

// ScalarUnknown returns the full-width scalar top element.
func ScalarUnknown() Scalar {
	return Scalar{
		TNUM: UnknownTnum(),
		U64:  fullU64Range(),
		S64:  fullS64Range(),
		U32:  fullU32Range(),
		S32:  fullS32Range(),
	}
}

// ScalarUnknownWidth returns a zero-extended unknown scalar that can occupy
// width bits, where width is 1, 2, 4 or 8 bytes.
func ScalarUnknownWidth(width uint8) (Scalar, error) {
	if width != 1 && width != 2 && width != 4 && width != 8 {
		return Scalar{}, fmt.Errorf("ebpfverify: invalid scalar width %d", width)
	}
	n := uint(width * 8)
	max := uint64(math.MaxUint64)
	if n < 64 {
		max = (uint64(1) << n) - 1
	}
	tn := Tnum{Mask: max}
	u32 := fullU32Range()
	s32 := fullS32Range()
	s64 := fullS64Range()
	if n < 64 {
		s64 = S64Range{Min: 0, Max: int64(max)}
	}
	if max <= u32Mask {
		u32 = U32Range{Min: 0, Max: uint32(max)}
		s32 = u32ToS32Range(u32)
	}
	s := Scalar{
		TNUM: tn,
		U64:  U64Range{Min: 0, Max: max},
		S64:  s64,
		U32:  u32,
		S32:  s32,
	}
	return scalarConstructorResult(s)
}

// ScalarConst64 returns the exact concrete unsigned 64-bit value v.
func ScalarConst64(v uint64) Scalar {
	s := Scalar{
		TNUM:         ExactTnum(v),
		U64:          U64Range{Min: v, Max: v},
		S64:          S64Range{Min: int64(v), Max: int64(v)},
		U32:          U32Range{Min: uint32(v), Max: uint32(v)},
		S32:          S32Range{Min: int32(v), Max: int32(v)},
		CompileConst: true,
	}
	out, ok := normalizeScalar(s)
	if !ok {
		panic("unreachable: constant scalar is empty")
	}
	return out
}

// ScalarConstSigned returns the exact concrete signed 64-bit value v.
func ScalarConstSigned(v int64) Scalar {
	return ScalarConst64(uint64(v))
}

// ScalarConst32 returns the exact zero-extended 32-bit value v.
func ScalarConst32(v uint32) Scalar {
	s := ScalarConst64(uint64(v))
	s.U32 = U32Range{Min: v, Max: v}
	s.S32 = S32Range{Min: int32(v), Max: int32(v)}
	return s
}

// ScalarRange returns an unsigned range with an initially unknown tnum.
func ScalarRange(min, max uint64) (Scalar, error) {
	if min > max {
		return Scalar{}, ErrEmptyDomain
	}
	s := Scalar{
		TNUM: UnknownTnum(),
		U64:  U64Range{Min: min, Max: max},
		S64:  fullS64Range(),
		U32:  fullU32Range(),
		S32:  fullS32Range(),
	}
	return scalarConstructorResult(s)
}

// ScalarSignedRange returns a signed range with an initially unknown tnum.
func ScalarSignedRange(min, max int64) (Scalar, error) {
	if min > max {
		return Scalar{}, ErrEmptyDomain
	}
	s := Scalar{
		TNUM: UnknownTnum(),
		U64:  fullU64Range(),
		S64:  S64Range{Min: min, Max: max},
		U32:  fullU32Range(),
		S32:  fullS32Range(),
	}
	return scalarConstructorResult(s)
}

// NewScalar builds a scalar from all five abstract views. The result is
// normalized; inconsistent or empty input is rejected with ErrEmptyDomain.
// NewScalar does not mark the value as a compile-time constant; construct
// trusted literals with ScalarConst64/ScalarConst32 or set CompileConst on the
// returned value explicitly.
func NewScalar(tn Tnum, u64 U64Range, s64 S64Range, u32 U32Range, s32 S32Range) (Scalar, error) {
	if u64.Min > u64.Max || s64.Min > s64.Max || u32.Min > u32.Max || s32.Min > s32.Max {
		return Scalar{}, ErrEmptyDomain
	}
	if tn.Value&tn.Mask != 0 {
		return Scalar{}, ErrEmptyDomain
	}
	return scalarConstructorResult(Scalar{TNUM: tn, U64: u64, S64: s64, U32: u32, S32: s32})
}

func scalarConstructorResult(s Scalar) (Scalar, error) {
	out, ok := normalizeScalar(s)
	if !ok {
		return Scalar{}, ErrEmptyDomain
	}
	return out, nil
}

// IsConstant reports whether the scalar denotes exactly one 64-bit value.
func (s Scalar) IsConstant() (uint64, bool) {
	if s.U64.Min != s.U64.Max {
		return 0, false
	}
	v := s.U64.Min
	if !s.TNUM.Contains(v) {
		return 0, false
	}
	return v, true
}

func (s Scalar) specSafe() bool {
	return s.CompileConst || s.SpecMasked
}

func normalizeScalar(s Scalar) (Scalar, bool) {
	for i := 0; i < 32; i++ {
		before := s
		var ok bool
		s, ok = normalizeScalarOnce(s)
		if !ok {
			return Scalar{}, false
		}
		if s == before {
			return s, true
		}
	}
	return s, true
}

func normalizeScalarOnce(s Scalar) (Scalar, bool) {
	if s.TNUM.Value&s.TNUM.Mask != 0 {
		return Scalar{}, false
	}

	// tnum -> u64 / s64.
	tu := U64Range{Min: s.TNUM.Value, Max: s.TNUM.Value | s.TNUM.Mask}
	if s.U64, _ = intersectU64(s.U64, tu); s.U64.Min > s.U64.Max {
		return Scalar{}, false
	}
	ts := tnumSignedRange(s.TNUM)
	if s.S64, _ = intersectS64(s.S64, ts); s.S64.Min > s.S64.Max {
		return Scalar{}, false
	}

	// u64 <-> s64.
	if u, ok := intersectU64WithS64(s.U64, s.S64); !ok {
		return Scalar{}, false
	} else {
		s.U64 = u
	}
	if s.S64, _ = intersectS64(s.S64, s64AllowedByU64(s.U64)); s.S64.Min > s.S64.Max {
		return Scalar{}, false
	}

	// tnum low 32 bits -> u32 / s32.
	t32 := tnumLow32(s.TNUM)
	tu32 := U32Range{Min: uint32(t32.Value), Max: uint32(t32.Value | t32.Mask)}
	if s.U32, _ = intersectU32(s.U32, tu32); s.U32.Min > s.U32.Max {
		return Scalar{}, false
	}
	ts32 := tnumSignedRange32(t32)
	if s.S32, _ = intersectS32(s.S32, ts32); s.S32.Min > s.S32.Max {
		return Scalar{}, false
	}

	// u32 <-> s32.
	if u, ok := intersectU32WithS32(s.U32, s.S32); !ok {
		return Scalar{}, false
	} else {
		s.U32 = u
	}
	if s.S32, _ = intersectS32(s.S32, u32ToS32Range(s.U32)); s.S32.Min > s.S32.Max {
		return Scalar{}, false
	}

	// The low 32 bits of every value in [u64.Min,u64.Max].
	tr := truncU64Range(s.U64)
	if s.U32, _ = intersectU32(s.U32, tr); s.U32.Min > s.U32.Max {
		return Scalar{}, false
	}
	if s.S32, _ = intersectS32(s.S32, u32ToS32Range(s.U32)); s.S32.Min > s.S32.Max {
		return Scalar{}, false
	}

	// If the 64-bit interval spans fewer than one 2^32 cycle, the u32
	// constraint can tighten it (and can detect impossible combinations).
	if u, ok := constrainU64ByU32(s.U64, s.U32); ok {
		s.U64 = u
	} else {
		return Scalar{}, false
	}
	if s.S64, _ = intersectS64(s.S64, s64AllowedByU64(s.U64)); s.S64.Min > s.S64.Max {
		return Scalar{}, false
	}

	// Learn fixed high bits from the 64-bit interval and fixed low bits from
	// the 32-bit interval. This is a sound bidirectional tnum reduction.
	pt := prefixTnum(s.U64.Min, s.U64.Max)
	pt32 := prefixTnum32(s.U32.Min, s.U32.Max)
	var ok bool
	if s.TNUM, ok = meetTnum(s.TNUM, pt); !ok {
		return Scalar{}, false
	}
	if s.TNUM, ok = meetTnumLow32(s.TNUM, pt32); !ok {
		return Scalar{}, false
	}

	return s, true
}

func intersectU64(a, b U64Range) (U64Range, bool) {
	if a.Min < b.Min {
		a.Min = b.Min
	}
	if a.Max > b.Max {
		a.Max = b.Max
	}
	return a, a.Min <= a.Max
}

func intersectS64(a, b S64Range) (S64Range, bool) {
	if a.Min < b.Min {
		a.Min = b.Min
	}
	if a.Max > b.Max {
		a.Max = b.Max
	}
	return a, a.Min <= a.Max
}

func intersectU32(a, b U32Range) (U32Range, bool) {
	if a.Min < b.Min {
		a.Min = b.Min
	}
	if a.Max > b.Max {
		a.Max = b.Max
	}
	return a, a.Min <= a.Max
}

func intersectS32(a, b S32Range) (S32Range, bool) {
	if a.Min < b.Min {
		a.Min = b.Min
	}
	if a.Max > b.Max {
		a.Max = b.Max
	}
	return a, a.Min <= a.Max
}

func tnumSignedRange(t Tnum) S64Range {
	minU := t.Value
	if t.Mask&sign64 != 0 {
		minU |= sign64
	}
	maxU := t.Value | t.Mask
	if t.Mask&sign64 != 0 {
		maxU &^= sign64
	}
	return S64Range{Min: int64(minU), Max: int64(maxU)}
}

func tnumSignedRange32(t Tnum) S32Range {
	minU := uint32(t.Value)
	if uint32(t.Mask)&sign32 != 0 {
		minU |= sign32
	}
	maxU := uint32(t.Value | t.Mask)
	if uint32(t.Mask)&sign32 != 0 {
		maxU &^= sign32
	}
	return S32Range{Min: int32(minU), Max: int32(maxU)}
}

func intersectU64WithS64(r U64Range, s S64Range) (U64Range, bool) {
	type part struct {
		r  U64Range
		ok bool
	}
	var parts []part
	if s.Max >= 0 {
		pos, ok := intersectU64(r, U64Range{Min: 0, Max: uint64(s.Max)})
		parts = append(parts, part{r: pos, ok: ok})
	}
	if s.Min < 0 {
		neg, ok := intersectU64(r, U64Range{Min: uint64(s.Min), Max: math.MaxUint64})
		parts = append(parts, part{r: neg, ok: ok})
	}
	var out U64Range
	n := 0
	for _, p := range parts {
		if !p.ok {
			continue
		}
		if n == 0 {
			out = p.r
		} else {
			out.Min = minU64(out.Min, p.r.Min)
			out.Max = maxU64(out.Max, p.r.Max)
		}
		n++
	}
	return out, n != 0
}

func s64AllowedByU64(r U64Range) S64Range {
	switch {
	case r.Max < sign64:
		return S64Range{Min: int64(r.Min), Max: int64(r.Max)}
	case r.Min >= sign64:
		return S64Range{Min: int64(r.Min), Max: int64(r.Max)}
	default:
		// A contiguous u64 interval crossing 2^63 contains both positive and
		// negative signed values. Its signed hull is the full signed range.
		return fullS64Range()
	}
}

func intersectU32WithS32(r U32Range, s S32Range) (U32Range, bool) {
	type part struct {
		r  U32Range
		ok bool
	}
	var parts []part
	if s.Max >= 0 {
		pos, ok := intersectU32(r, U32Range{Min: 0, Max: uint32(s.Max)})
		parts = append(parts, part{r: pos, ok: ok})
	}
	if s.Min < 0 {
		neg, ok := intersectU32(r, U32Range{Min: uint32(s.Min), Max: math.MaxUint32})
		parts = append(parts, part{r: neg, ok: ok})
	}
	var out U32Range
	n := 0
	for _, p := range parts {
		if !p.ok {
			continue
		}
		if n == 0 {
			out = p.r
		} else {
			out.Min = minU32(out.Min, p.r.Min)
			out.Max = maxU32(out.Max, p.r.Max)
		}
		n++
	}
	return out, n != 0
}

func u32ToS32Range(r U32Range) S32Range {
	switch {
	case r.Max < uint32(1<<31):
		return S32Range{Min: int32(r.Min), Max: int32(r.Max)}
	case r.Min >= uint32(1<<31):
		return S32Range{Min: int32(r.Min), Max: int32(r.Max)}
	default:
		return fullS32Range()
	}
}

func truncU64Range(r U64Range) U32Range {
	if r.Max-r.Min > u32Mask {
		return fullU32Range()
	}
	lo := uint32(r.Min)
	hi := uint32(r.Max)
	if lo <= hi {
		return U32Range{Min: lo, Max: hi}
	}
	// The residue set wraps. Its single-interval hull starts at zero.
	if lo > hi {
		return U32Range{Min: 0, Max: lo}
	}
	return fullU32Range()
}

// constrainU64ByU32 intersects a short u64 interval with a low-32-bit
// constraint. Longer intervals cover every residue and cannot be narrowed.
func constrainU64ByU32(r U64Range, u U32Range) (U64Range, bool) {
	span := r.Max - r.Min
	if span > u32Mask {
		return r, true
	}
	if span == u32Mask && uint32(r.Min) == 0 {
		return r, true
	}

	start := uint32(r.Min)
	baseDelta := r.Min - uint64(start)
	add := func(cycle uint64, residue uint32) uint64 {
		return baseDelta + cycle + uint64(residue)
	}

	end64 := uint64(start) + span
	var candidates [2]U64Range
	n := 0
	addPart := func(a, b uint32, cycle uint64) {
		lo := a
		hi := b
		if lo < u.Min {
			lo = u.Min
		}
		if hi > u.Max {
			hi = u.Max
		}
		if lo > hi {
			return
		}
		if b < a {
			return
		}
		candidates[n] = U64Range{
			Min: add(cycle, lo),
			Max: add(cycle, hi),
		}
		n++
	}

	if end64 < u32Mod {
		addPart(start, uint32(end64), 0)
	} else {
		addPart(start, math.MaxUint32, 0)
		addPart(0, uint32(end64-u32Mod), u32Mod)
	}
	if n == 0 {
		return U64Range{}, false
	}
	if n == 1 {
		return candidates[0], true
	}
	return U64Range{
		Min: minU64(candidates[0].Min, candidates[1].Min),
		Max: maxU64(candidates[0].Max, candidates[1].Max),
	}, true
}

func prefixTnum(lo, hi uint64) Tnum {
	if lo > hi {
		return Tnum{}
	}
	d := lo ^ hi
	if d == 0 {
		return ExactTnum(lo)
	}
	bit := bits.Len64(d) - 1
	var mask uint64
	if bit >= 63 {
		mask = math.MaxUint64
	} else {
		mask = (uint64(1) << (bit + 1)) - 1
	}
	return Tnum{Value: lo &^ mask, Mask: mask}
}

func prefixTnum32(lo, hi uint32) Tnum {
	if lo > hi {
		return Tnum{}
	}
	d := lo ^ hi
	if d == 0 {
		return ExactTnum(uint64(lo))
	}
	bit := bits.Len32(d) - 1
	var mask uint32
	if bit >= 31 {
		mask = math.MaxUint32
	} else {
		mask = (uint32(1) << (bit + 1)) - 1
	}
	return Tnum{Value: uint64(lo &^ mask), Mask: uint64(mask)}
}

func tnumLow32(t Tnum) Tnum {
	return Tnum{Value: t.Value & u32Mask, Mask: t.Mask & u32Mask}
}

// meetTnum returns the intersection of two tnums as a sound tnum.
func meetTnum(a, b Tnum) (Tnum, bool) {
	fixedOne := a.Value | b.Value
	fixedZero := a.fixedZero() | b.fixedZero()
	if fixedOne&fixedZero != 0 {
		return Tnum{}, false
	}
	return Tnum{Value: fixedOne, Mask: ^(fixedOne | fixedZero)}, true
}

func meetTnumLow32(a, b Tnum) (Tnum, bool) {
	low, ok := meetTnum(tnumLow32(a), tnumLow32(b))
	if !ok {
		return Tnum{}, false
	}
	hiValue := a.Value &^ u32Mask
	hiMask := a.Mask &^ u32Mask
	return Tnum{Value: hiValue | low.Value, Mask: hiMask | low.Mask}, true
}

func unionTnum(a, b Tnum) Tnum {
	fixedOne := a.Value & b.Value
	fixedZero := a.fixedZero() & b.fixedZero()
	return Tnum{Value: fixedOne, Mask: ^(fixedOne | fixedZero)}
}

func minU64(a, b uint64) uint64 {
	if a < b {
		return a
	}
	return b
}

func maxU64(a, b uint64) uint64 {
	if a > b {
		return a
	}
	return b
}

func minI64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

func maxI64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

func minU32(a, b uint32) uint32 {
	if a < b {
		return a
	}
	return b
}

func maxU32(a, b uint32) uint32 {
	if a > b {
		return a
	}
	return b
}

func minI32(a, b int32) int32 {
	if a < b {
		return a
	}
	return b
}

func maxI32(a, b int32) int32 {
	if a > b {
		return a
	}
	return b
}

func mergeScalars(a, b Scalar) (Scalar, bool) {
	s := Scalar{
		TNUM: unionTnum(a.TNUM, b.TNUM),
		U64: U64Range{
			Min: minU64(a.U64.Min, b.U64.Min),
			Max: maxU64(a.U64.Max, b.U64.Max),
		},
		S64: S64Range{
			Min: minI64(a.S64.Min, b.S64.Min),
			Max: maxI64(a.S64.Max, b.S64.Max),
		},
		U32: U32Range{
			Min: minU32(a.U32.Min, b.U32.Min),
			Max: maxU32(a.U32.Max, b.U32.Max),
		},
		S32: S32Range{
			Min: minI32(a.S32.Min, b.S32.Min),
			Max: maxI32(a.S32.Max, b.S32.Max),
		},
		SpecMasked:   a.specSafe() && b.specSafe(),
		CompileConst: a.CompileConst && b.CompileConst && a.U64 == b.U64,
	}
	return normalizeScalar(s)
}
