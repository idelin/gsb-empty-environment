package ebpfverify

import (
	"math"
	"testing"
)

func TestEightBitExhaustiveSoundness(t *testing.T) {
	ops64 := []Op{
		OpAdd64, OpSub64,
		OpAnd64, OpOr64, OpXor64,
		OpLsh64, OpRsh64, OpArsh64,
	}
	ops32 := []Op{
		OpAdd32, OpSub32,
		OpAnd32, OpOr32, OpXor32,
		OpLsh32, OpRsh32, OpArsh32,
	}

	for _, op := range ops64 {
		op := op
		t.Run(op.String(), func(t *testing.T) {
			lo, err := ScalarRange(0, 0xff)
			if err != nil {
				t.Fatal(err)
			}
			hi, err := ScalarRange(0, 0xff)
			if err != nil {
				t.Fatal(err)
			}
			abstract, ok := evalALU64(op, lo, hi)
			if !ok {
				t.Fatalf("%s produced an empty abstract result", op)
			}
			for a := uint64(0); a <= 0xff; a++ {
				for b := uint64(0); b <= 0xff; b++ {
					concrete := concrete64(op, a, b)
					checkScalarContains(t, abstract, concrete, "%s(%d,%d)", op, a, b)
				}
			}
		})
	}

	for _, op := range ops32 {
		op := op
		t.Run(op.String(), func(t *testing.T) {
			lo, err := ScalarRange(0, 0xff)
			if err != nil {
				t.Fatal(err)
			}
			hi, err := ScalarRange(0, 0xff)
			if err != nil {
				t.Fatal(err)
			}
			abstract, ok := evalALU32(op, lo, hi)
			if !ok {
				t.Fatalf("%s produced an empty abstract result", op)
			}
			for a := uint64(0); a <= 0xff; a++ {
				for b := uint64(0); b <= 0xff; b++ {
					concrete := concrete32(op, a, b)
					checkScalarContains(t, abstract, concrete, "%s(%d,%d)", op, a, b)
				}
			}
		})
	}

	// Signed 8-bit inputs exercise ARSH sign extension while the implementation
	// under test remains the real 32-bit ALU path.
	for a := 0; a <= 0xff; a++ {
		for b := 0; b <= 31; b++ {
			as := ScalarConst32(uint32(int32(int8(a))))
			bs := ScalarConst32(uint32(b))
			out, ok := evalALU32(OpArsh32, as, bs)
			if !ok {
				t.Fatalf("arsh32(%d,%d) is empty", a, b)
			}
			concrete := uint64(uint32(int32(int8(a)) >> uint(b)))
			checkScalarContains(t, out, concrete, "arsh32 signed8(%d,%d)", a, b)
		}
	}
}

func TestTnumArithmeticMatchesExhaustiveEightBitTruthTable(t *testing.T) {
	ops := []Op{OpAdd64, OpSub64, OpAnd64, OpOr64, OpXor64}
	for _, op := range ops {
		for a := uint64(0); a <= 0xff; a++ {
			for b := uint64(0); b <= 0xff; b++ {
				as := ScalarConst64(a)
				bs := ScalarConst64(b)
				out, ok := evalALU64(op, as, bs)
				if !ok {
					t.Fatalf("%s(%d,%d) is empty", op, a, b)
				}
				want := concrete64(op, a, b)
				if v, exact := out.IsConstant(); !exact || v != want {
					t.Fatalf("%s exact result: got (%x,%v), want %x", op, v, exact, want)
				}
			}
		}
	}
}

func TestFourBitTnumExhaustiveSoundness(t *testing.T) {
	ops := []Op{
		OpAdd64, OpSub64, OpAnd64, OpOr64, OpXor64,
		OpLsh64, OpRsh64, OpArsh64,
	}
	var tnums []Tnum
	for value := uint64(0); value < 16; value++ {
		for mask := uint64(0); mask < 16; mask++ {
			if value&mask == 0 {
				tnums = append(tnums, Tnum{Value: value, Mask: mask})
			}
		}
	}

	for _, op := range ops {
		op := op
		t.Run(op.String(), func(t *testing.T) {
			for _, ta := range tnums {
				for _, tb := range tnums {
					a, err := newFourBitScalar(ta)
					if err != nil {
						t.Fatalf("tnum %+v produced empty scalar: %v", ta, err)
					}
					b, err := newFourBitScalar(tb)
					if err != nil {
						t.Fatalf("tnum %+v produced empty scalar: %v", tb, err)
					}
					abstract, ok := evalALU64(op, a, b)
					if !ok {
						t.Fatalf("%s(%+v,%+v) produced an empty result; a=%+v b=%+v", op, ta, tb, a, b)
					}
					for av := uint64(0); av < 16; av++ {
						if !ta.Contains(av) {
							continue
						}
						for bv := uint64(0); bv < 16; bv++ {
							if !tb.Contains(bv) {
								continue
							}
							checkScalarContains(t, abstract, concrete64(op, av, bv), "%s(%+v,%+v)", op, ta, tb)
						}
					}
				}
			}
		})
	}
}

func newFourBitScalar(tn Tnum) (Scalar, error) {
	return NewScalar(
		tn,
		U64Range{Min: 0, Max: 15},
		S64Range{Min: 0, Max: 15},
		U32Range{Min: 0, Max: 15},
		S32Range{Min: 0, Max: 15},
	)
}

func TestFourBitIntervalExhaustiveSoundness(t *testing.T) {
	ops64 := []Op{
		OpAdd64, OpSub64, OpAnd64, OpOr64, OpXor64,
		OpLsh64, OpRsh64, OpArsh64,
	}
	ops32 := []Op{
		OpAdd32, OpSub32, OpAnd32, OpOr32, OpXor32,
		OpLsh32, OpRsh32, OpArsh32,
	}
	type interval struct {
		lo, hi uint64
	}
	var intervals []interval
	for lo := uint64(0); lo < 16; lo++ {
		for hi := lo; hi < 16; hi++ {
			intervals = append(intervals, interval{lo: lo, hi: hi})
		}
	}
	for _, test := range []struct {
		ops      []Op
		eval     func(Op, Scalar, Scalar) (Scalar, bool)
		concrete func(Op, uint64, uint64) uint64
	}{
		{ops: ops64, eval: evalALU64, concrete: concrete64},
		{ops: ops32, eval: evalALU32, concrete: concrete32},
	} {
		for _, op := range test.ops {
			op, eval, concrete := op, test.eval, test.concrete
			t.Run(op.String(), func(t *testing.T) {
				for _, ia := range intervals {
					a, err := ScalarRange(ia.lo, ia.hi)
					if err != nil {
						t.Fatal(err)
					}
					for _, ib := range intervals {
						b, err := ScalarRange(ib.lo, ib.hi)
						if err != nil {
							t.Fatal(err)
						}
						abstract, ok := eval(op, a, b)
						if !ok {
							t.Fatalf("%s([%d,%d],[%d,%d]) produced an empty result", op, ia.lo, ia.hi, ib.lo, ib.hi)
						}
						for av := ia.lo; av <= ia.hi; av++ {
							for bv := ib.lo; bv <= ib.hi; bv++ {
								checkScalarContains(t, abstract, concrete(op, av, bv),
									"%s([%d,%d],[%d,%d])", op, ia.lo, ia.hi, ib.lo, ib.hi)
							}
						}
					}
				}
			})
		}
	}
}

func concrete64(op Op, a, b uint64) uint64 {
	switch op {
	case OpAdd64:
		return a + b
	case OpSub64:
		return a - b
	case OpAnd64:
		return a & b
	case OpOr64:
		return a | b
	case OpXor64:
		return a ^ b
	case OpLsh64:
		return a << (b & 63)
	case OpRsh64:
		return a >> (b & 63)
	case OpArsh64:
		return uint64(int64(a) >> (b & 63))
	default:
		panic("bad op")
	}
}

func concrete32(op Op, a, b uint64) uint64 {
	x := uint32(a)
	y := uint32(b)
	switch op {
	case OpAdd32:
		return uint64(x + y)
	case OpSub32:
		return uint64(x - y)
	case OpAnd32:
		return uint64(x & y)
	case OpOr32:
		return uint64(x | y)
	case OpXor32:
		return uint64(x ^ y)
	case OpLsh32:
		return uint64(x << (y & 31))
	case OpRsh32:
		return uint64(x >> (y & 31))
	case OpArsh32:
		return uint64(uint32(int32(x) >> (y & 31)))
	default:
		panic("bad op")
	}
}

func checkScalarContains(t *testing.T, s Scalar, v uint64, format string, args ...any) {
	t.Helper()
	if !s.TNUM.Contains(v) {
		t.Fatalf(format+" excludes tnum value 0x%x (tnum=%+v)", append(args, v, s.TNUM)...)
	}
	if v < s.U64.Min || v > s.U64.Max {
		t.Fatalf(format+" excludes u64 value %d (range=[%d,%d])", append(args, v, s.U64.Min, s.U64.Max)...)
	}
	sv := int64(v)
	if sv < s.S64.Min || sv > s.S64.Max {
		t.Fatalf(format+" excludes s64 value %d (range=[%d,%d])", append(args, sv, s.S64.Min, s.S64.Max)...)
	}
	u32 := uint32(v)
	if u32 < s.U32.Min || u32 > s.U32.Max {
		t.Fatalf(format+" excludes u32 value %d (range=[%d,%d])", append(args, u32, s.U32.Min, s.U32.Max)...)
	}
	s32 := int32(u32)
	if s32 < s.S32.Min || s32 > s.S32.Max {
		t.Fatalf(format+" excludes s32 value %d (range=[%d,%d])", append(args, s32, s.S32.Min, s.S32.Max)...)
	}
}

func TestALU32ZeroExtension(t *testing.T) {
	zero := ScalarConst64(0)
	one := ScalarConst64(1)
	out, ok := evalALU32(OpSub32, zero, one)
	if !ok {
		t.Fatal("sub32 is empty")
	}
	if out.U64.Min != math.MaxUint32 || out.U64.Max != math.MaxUint32 {
		t.Fatalf("32-bit -1 was not zero-extended: u64=%+v", out.U64)
	}
	if out.U32.Min != math.MaxUint32 || out.U32.Max != math.MaxUint32 {
		t.Fatalf("u32 result is not 0xffffffff: %+v", out.U32)
	}
	if out.S32.Min != -1 || out.S32.Max != -1 {
		t.Fatalf("s32 result is not -1: %+v", out.S32)
	}
}

func TestALU32ArithmeticShiftZeroExtension(t *testing.T) {
	neg := ScalarConst32(0x80000000)
	shift := ScalarConst32(31)
	out, ok := evalALU32(OpArsh32, neg, shift)
	if !ok {
		t.Fatal("arsh32 is empty")
	}
	if out.U64.Min != math.MaxUint32 || out.U64.Max != math.MaxUint32 {
		t.Fatalf("arsh32(0x80000000,31) should be zero-extended 0xffffffff, got %+v", out)
	}
	if out.S32.Min != -1 || out.S32.Max != -1 {
		t.Fatalf("arsh32 signed result should be -1, got %+v", out.S32)
	}
}
