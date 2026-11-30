package ebpfverify

import (
	"math"
	"math/bits"
)

func maskForWidth(width uint8) uint64 {
	if width == 64 {
		return math.MaxUint64
	}
	return u32Mask
}

func truncate32(s Scalar) (Scalar, bool) {
	r := Scalar{
		TNUM:         tnumLow32(s.TNUM),
		U64:          U64Range{Min: uint64(s.U32.Min), Max: uint64(s.U32.Max)},
		S64:          S64Range{Min: 0, Max: int64(s.U32.Max)},
		U32:          s.U32,
		S32:          fullS32Range(),
		SpecMasked:   s.SpecMasked,
		CompileConst: s.CompileConst,
	}
	return normalizeScalar(r)
}

func scalarFrom32(tn Tnum, u U32Range) (Scalar, bool) {
	r := Scalar{
		TNUM: Tnum{Value: tn.Value & u32Mask, Mask: tn.Mask & u32Mask},
		U64:  U64Range{Min: uint64(u.Min), Max: uint64(u.Max)},
		S64:  S64Range{Min: 0, Max: int64(u.Max)},
		U32:  u,
		S32:  fullS32Range(),
	}
	return normalizeScalar(r)
}

func scalarFrom64(tn Tnum, u U64Range) (Scalar, bool) {
	r := Scalar{
		TNUM: tn,
		U64:  u,
		S64:  fullS64Range(),
		U32:  fullU32Range(),
		S32:  fullS32Range(),
	}
	return normalizeScalar(r)
}

func scalarFromSigned64(tn Tnum, r S64Range) (Scalar, bool) {
	u := u64HullForS64(r)
	s := Scalar{
		TNUM: tn,
		U64:  u,
		S64:  r,
		U32:  fullU32Range(),
		S32:  fullS32Range(),
	}
	return normalizeScalar(s)
}

func u64HullForS64(r S64Range) U64Range {
	switch {
	case r.Min >= 0:
		return U64Range{Min: uint64(r.Min), Max: uint64(r.Max)}
	case r.Max < 0:
		return U64Range{Min: uint64(r.Min), Max: uint64(r.Max)}
	default:
		return fullU64Range()
	}
}

func u32HullForS32(r S32Range) U32Range {
	switch {
	case r.Min >= 0:
		return U32Range{Min: uint32(r.Min), Max: uint32(r.Max)}
	case r.Max < 0:
		return U32Range{Min: uint32(r.Min), Max: uint32(r.Max)}
	default:
		return fullU32Range()
	}
}

func evalALU64(op Op, a, b Scalar) (Scalar, bool) {
	switch op {
	case OpMov64:
		return a, true
	case OpAdd64:
		return evalAdd64(a, b)
	case OpSub64:
		return evalSub64(a, b)
	case OpAnd64, OpOr64, OpXor64:
		return evalBitwise64(op, a, b)
	case OpLsh64, OpRsh64, OpArsh64:
		return evalShift64(op, a, b)
	default:
		return Scalar{}, false
	}
}

func evalALU32(op Op, a, b Scalar) (Scalar, bool) {
	a32, ok := truncate32(a)
	if !ok {
		return Scalar{}, false
	}
	b32, ok := truncate32(b)
	if !ok {
		return Scalar{}, false
	}
	switch op {
	case OpMov32:
		return a32, true
	case OpAdd32:
		u := addModRange(
			U64Range{Min: uint64(a32.U32.Min), Max: uint64(a32.U32.Max)},
			U64Range{Min: uint64(b32.U32.Min), Max: uint64(b32.U32.Max)},
			32,
		)
		tn := tnumAdd(tnumLow32(a32.TNUM), tnumLow32(b32.TNUM))
		return scalarFrom32(tn, U32Range{Min: uint32(u.Min), Max: uint32(u.Max)})
	case OpSub32:
		u := subModRange(
			U64Range{Min: uint64(a32.U32.Min), Max: uint64(a32.U32.Max)},
			U64Range{Min: uint64(b32.U32.Min), Max: uint64(b32.U32.Max)},
			32,
		)
		tn := tnumSub(tnumLow32(a32.TNUM), tnumLow32(b32.TNUM))
		return scalarFrom32(tn, U32Range{Min: uint32(u.Min), Max: uint32(u.Max)})
	case OpAnd32, OpOr32, OpXor32:
		return evalBitwise32(op, a32, b32)
	case OpLsh32, OpRsh32, OpArsh32:
		return evalShift32(op, a32, b32)
	default:
		return Scalar{}, false
	}
}

func evalAdd64(a, b Scalar) (Scalar, bool) {
	u := addModRange(a.U64, b.U64, 64)
	tn := tnumAdd(a.TNUM, b.TNUM)
	return scalarFrom64(tn, u)
}

func evalSub64(a, b Scalar) (Scalar, bool) {
	u := subModRange(a.U64, b.U64, 64)
	tn := tnumSub(a.TNUM, b.TNUM)
	return scalarFrom64(tn, u)
}

func evalBitwise64(op Op, a, b Scalar) (Scalar, bool) {
	var tn Tnum
	var u U64Range
	switch op {
	case OpAnd64:
		tn = tnumAnd(a.TNUM, b.TNUM)
		u = U64Range{Min: 0, Max: minU64(a.U64.Max, b.U64.Max)}
	case OpOr64:
		tn = tnumOr(a.TNUM, b.TNUM)
		u = U64Range{
			Min: maxU64(a.U64.Min, b.U64.Min),
			Max: bitWidthMask(maxU64(a.U64.Max, b.U64.Max)),
		}
	case OpXor64:
		tn = tnumXor(a.TNUM, b.TNUM)
		u = U64Range{Min: 0, Max: bitWidthMask(maxU64(a.U64.Max, b.U64.Max))}
	default:
		return Scalar{}, false
	}
	if tnU, _ := intersectU64(u, U64Range{Min: tn.Value, Max: tn.Value | tn.Mask}); tnU.Min <= tnU.Max {
		u = tnU
	}
	return scalarFrom64(tn, u)
}

func evalBitwise32(op Op, a, b Scalar) (Scalar, bool) {
	var tn Tnum
	var u U32Range
	aTn := tnumLow32(a.TNUM)
	bTn := tnumLow32(b.TNUM)
	switch op {
	case OpAnd32:
		tn = tnumAnd(aTn, bTn)
		u = U32Range{Min: 0, Max: minU32(a.U32.Max, b.U32.Max)}
	case OpOr32:
		tn = tnumOr(aTn, bTn)
		u = U32Range{
			Min: maxU32(a.U32.Min, b.U32.Min),
			Max: uint32(bitWidthMask(uint64(maxU32(a.U32.Max, b.U32.Max)))),
		}
	case OpXor32:
		tn = tnumXor(aTn, bTn)
		u = U32Range{Min: 0, Max: uint32(bitWidthMask(uint64(maxU32(a.U32.Max, b.U32.Max))))}
	default:
		return Scalar{}, false
	}
	tnLo := U32Range{Min: uint32(tn.Value), Max: uint32(tn.Value | tn.Mask)}
	if x, ok := intersectU32(u, tnLo); ok {
		u = x
	}
	return scalarFrom32(tn, u)
}

func evalShift64(op Op, a, b Scalar) (Scalar, bool) {
	minS, maxS, fixed := shiftRange(b, 64)
	if op == OpArsh64 {
		var sr S64Range
		if fixed {
			sr = S64Range{Min: a.S64.Min >> uint(minS), Max: a.S64.Max >> uint(minS)}
		} else {
			sr = S64Range{
				Min: a.S64.Min >> uint(maxS),
				Max: a.S64.Max >> uint(minS),
			}
		}
		tn := shiftedTnum64(op, a.TNUM, minS, fixed)
		return scalarFromSigned64(tn, sr)
	}

	var u U64Range
	switch op {
	case OpLsh64:
		if fixed {
			if a.U64.Max <= math.MaxUint64>>uint(minS) {
				u = U64Range{Min: a.U64.Min << uint(minS), Max: a.U64.Max << uint(minS)}
			} else {
				u = fullU64Range()
			}
		} else if a.U64.Max <= math.MaxUint64>>uint(maxS) {
			u = U64Range{Min: a.U64.Min << uint(minS), Max: a.U64.Max << uint(maxS)}
		} else {
			u = fullU64Range()
		}
	case OpRsh64:
		if fixed {
			u = U64Range{Min: a.U64.Min >> uint(minS), Max: a.U64.Max >> uint(minS)}
		} else {
			u = U64Range{Min: a.U64.Min >> uint(maxS), Max: a.U64.Max >> uint(minS)}
		}
	default:
		return Scalar{}, false
	}
	tn := shiftedTnum64(op, a.TNUM, minS, fixed)
	return scalarFrom64(tn, u)
}

func evalShift32(op Op, a, b Scalar) (Scalar, bool) {
	minS, maxS, fixed := shiftRange(b, 32)
	if op == OpArsh32 {
		tn := shiftedTnum32(op, a.TNUM, minS, fixed)
		var sr S32Range
		if fixed {
			sr = S32Range{Min: a.S32.Min >> uint(minS), Max: a.S32.Max >> uint(minS)}
		} else {
			sr = S32Range{
				Min: a.S32.Min >> uint(maxS),
				Max: a.S32.Max >> uint(minS),
			}
		}
		u := u32HullForS32(sr)
		s, ok := scalarFrom32(tn, u)
		if !ok {
			return Scalar{}, false
		}
		s.S32 = sr
		return normalizeScalar(s)
	}

	var u U64Range
	in := U64Range{Min: uint64(a.U32.Min), Max: uint64(a.U32.Max)}
	switch op {
	case OpLsh32:
		if fixed {
			if in.Max <= u32Mask>>uint(minS) {
				u = U64Range{Min: in.Min << uint(minS), Max: in.Max << uint(minS)}
			} else {
				u = U64Range{Min: 0, Max: u32Mask}
			}
		} else if in.Max <= u32Mask>>uint(maxS) {
			u = U64Range{Min: in.Min << uint(minS), Max: in.Max << uint(maxS)}
		} else {
			u = U64Range{Min: 0, Max: u32Mask}
		}
	case OpRsh32:
		if fixed {
			u = U64Range{Min: in.Min >> uint(minS), Max: in.Max >> uint(minS)}
		} else {
			u = U64Range{Min: in.Min >> uint(maxS), Max: in.Max >> uint(minS)}
		}
	default:
		return Scalar{}, false
	}
	tn := shiftedTnum32(op, a.TNUM, minS, fixed)
	return scalarFrom32(tn, U32Range{Min: uint32(u.Min), Max: uint32(u.Max)})
}

func shiftRange(b Scalar, width uint8) (min, max uint8, fixed bool) {
	if v, ok := b.IsConstant(); ok {
		s := uint8(v & uint64(width-1))
		return s, s, true
	}
	if width == 32 {
		if b.U32.Min == b.U32.Max {
			return uint8(b.U32.Min & 31), 0, true
		}
		if b.U32.Min/32 == b.U32.Max/32 {
			return uint8(b.U32.Min & 31), uint8(b.U32.Max & 31), false
		}
		return 0, 31, false
	}
	if b.U64.Min == b.U64.Max {
		return uint8(b.U64.Min & 63), 0, true
	}
	if b.U64.Min/64 == b.U64.Max/64 {
		return uint8(b.U64.Min & 63), uint8(b.U64.Max & 63), false
	}
	return 0, 63, false
}

func shiftedTnum64(op Op, t Tnum, s uint8, fixed bool) Tnum {
	if !fixed {
		return UnknownTnum()
	}
	switch op {
	case OpLsh64:
		return Tnum{Value: t.Value << uint(s), Mask: t.Mask << uint(s)}
	case OpRsh64:
		return Tnum{Value: t.Value >> uint(s), Mask: t.Mask >> uint(s)}
	case OpArsh64:
		v := t.Value >> uint(s)
		m := t.Mask >> uint(s)
		if s == 0 {
			return Tnum{Value: v, Mask: m}
		}
		fill := (uint64(1)<<uint(s) - 1) << uint(64-s)
		if t.Mask&sign64 != 0 {
			m |= fill
		} else if t.Value&sign64 != 0 {
			v |= fill
		}
		return Tnum{Value: v, Mask: m}
	}
	return UnknownTnum()
}

func shiftedTnum32(op Op, t Tnum, s uint8, fixed bool) Tnum {
	if !fixed {
		return Tnum{Mask: u32Mask}
	}
	t = tnumLow32(t)
	switch op {
	case OpLsh32:
		return Tnum{Value: (t.Value << uint(s)) & u32Mask, Mask: (t.Mask << uint(s)) & u32Mask}
	case OpRsh32:
		return Tnum{Value: (t.Value >> uint(s)) & u32Mask, Mask: (t.Mask >> uint(s)) & u32Mask}
	case OpArsh32:
		v := (t.Value >> uint(s)) & u32Mask
		m := (t.Mask >> uint(s)) & u32Mask
		if s == 0 {
			return Tnum{Value: v, Mask: m}
		}
		fill := (uint32(1)<<uint(s) - 1) << uint(32-s)
		if uint32(t.Mask)&sign32 != 0 {
			m |= uint64(fill)
		} else if uint32(t.Value)&sign32 != 0 {
			v |= uint64(fill)
		}
		return Tnum{Value: v, Mask: m}
	}
	return Tnum{Mask: u32Mask}
}

func addModRange(a, b U64Range, width uint8) U64Range {
	if width == 32 {
		lo := a.Min + b.Min
		hi := a.Max + b.Max
		if hi < u32Mod {
			return U64Range{Min: lo, Max: hi}
		}
		if lo >= u32Mod {
			return U64Range{Min: lo - u32Mod, Max: hi - u32Mod}
		}
		return U64Range{Min: 0, Max: u32Mask}
	}
	lo, cLo := bits.Add64(a.Min, b.Min, 0)
	hi, cHi := bits.Add64(a.Max, b.Max, 0)
	if cLo == cHi {
		return U64Range{Min: lo, Max: hi}
	}
	return fullU64Range()
}

func subModRange(a, b U64Range, width uint8) U64Range {
	mod := maskForWidth(width)
	if a.Min >= b.Max {
		return U64Range{Min: a.Min - b.Max, Max: a.Max - b.Min}
	}
	if a.Max < b.Min {
		hiMag := b.Max - a.Min
		loMag := b.Min - a.Max
		return U64Range{Min: negMod(hiMag, width), Max: negMod(loMag, width)}
	}
	return U64Range{Min: 0, Max: mod}
}

func negMod(v uint64, width uint8) uint64 {
	if width == 32 {
		return uint64(uint32(0 - uint32(v)))
	}
	return ^v + 1
}

func bitWidthMask(v uint64) uint64 {
	if v == 0 {
		return 0
	}
	n := bits.Len64(v)
	if n >= 64 {
		return math.MaxUint64
	}
	return (uint64(1) << n) - 1
}

func tnumAdd(a, b Tnum) Tnum {
	sm := a.Mask + b.Mask
	sv := a.Value + b.Value
	sigma := sm + sv
	chi := sigma ^ sv
	mu := chi | a.Mask | b.Mask
	return Tnum{Value: sv &^ mu, Mask: mu}
}

func tnumSub(a, b Tnum) Tnum {
	dv := a.Value - b.Value
	alpha := dv + a.Mask
	beta := dv - b.Mask
	chi := alpha ^ beta
	mu := chi | a.Mask | b.Mask
	return Tnum{Value: dv &^ mu, Mask: mu}
}

func tnumAnd(a, b Tnum) Tnum {
	fixedOne := a.Value & b.Value
	fixedZero := a.fixedZero() | b.fixedZero()
	return Tnum{Value: fixedOne, Mask: ^(fixedOne | fixedZero)}
}

func tnumOr(a, b Tnum) Tnum {
	fixedOne := a.Value | b.Value
	fixedZero := a.fixedZero() & b.fixedZero()
	return Tnum{Value: fixedOne, Mask: ^(fixedOne | fixedZero)}
}

func tnumXor(a, b Tnum) Tnum {
	known := ^(a.Mask | b.Mask)
	return Tnum{
		Value: (a.Value ^ b.Value) & known,
		Mask:  a.Mask | b.Mask,
	}
}

func isPow2MinusOne(v uint64) bool {
	return v == math.MaxUint64 || v&(v+1) == 0
}
