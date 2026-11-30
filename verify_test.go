package ebpfverify

import (
	"errors"
	"math"
	"testing"
)

func testConfig() Config {
	cfg := DefaultConfig()
	cfg.Context = NewRegion(0x100000, 64)
	cfg.MapValue = NewRegion(0x200000, 64)
	cfg.Stack = NewRegion(0x300000, 512)
	return cfg
}

func TestSafeContextAndStackAccesses(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpLdx, Dst: 0, Src: 1, Off: 8, Size: 8},
		{Op: OpStx, Dst: 10, Src: 0, Off: -8, Size: 8},
		{Op: OpExit},
	}
	rep, err := Analyze(p, cfg)
	if err != nil {
		t.Fatal(err)
	}
	if len(rep.Accesses) != 2 {
		t.Fatalf("expected two accesses, got %+v", rep.Accesses)
	}
	if rep.Accesses[0].MinOffset != 8 || rep.Accesses[0].MaxOffset != 8 {
		t.Fatalf("unexpected context access: %+v", rep.Accesses[0])
	}
	if rep.Accesses[1].MinOffset != 504 || rep.Accesses[1].MaxOffset != 504 {
		t.Fatalf("unexpected stack access: %+v", rep.Accesses[1])
	}
}

func TestOutOfBoundsContextAccess(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpLdx, Dst: 0, Src: 1, Off: 64, Size: 8},
		{Op: OpExit},
	}
	err := Verify(p, cfg)
	if !errors.Is(err, ErrOutOfBounds) {
		t.Fatalf("expected ErrOutOfBounds, got %v", err)
	}
}

func TestSpectreMaskRequiredForUnknownPointerOffset(t *testing.T) {
	cfg := testConfig()
	offsets, err := ScalarRange(0, 4095)
	if err != nil {
		t.Fatal(err)
	}
	cfg = cfg.WithRegister(2, ScalarValue(offsets))

	unmasked := []Instruction{
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	if err := Verify(unmasked, cfg); !errors.Is(err, ErrUnsafeSpeculation) {
		t.Fatalf("unmasked pointer addition should be rejected, got %v", err)
	}

	masked := []Instruction{
		{Op: OpAnd64, Dst: 2, Imm: 7, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	if err := Verify(masked, cfg); err != nil {
		t.Fatalf("masked pointer addition should verify: %v", err)
	}

	tooWide := []Instruction{
		{Op: OpAnd64, Dst: 2, Imm: 4095, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	if err := Verify(tooWide, cfg); !errors.Is(err, ErrOutOfBounds) {
		t.Fatalf("mask must be checked against the object bound, got %v", err)
	}
}

func TestBranchSingletonIsNotACompileTimeConstant(t *testing.T) {
	cfg := testConfig()
	offsets, err := ScalarRange(0, 4095)
	if err != nil {
		t.Fatal(err)
	}
	cfg = cfg.WithRegister(2, ScalarValue(offsets))

	// The false edge of JNE refines r2 to exactly 5, but that singleton is
	// still attacker-influenced under speculation and must not bypass the
	// pointer-offset mask requirement.
	p := []Instruction{
		{Op: OpJne64, Dst: 2, Imm: 5, Off: 2, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	err = Verify(p, cfg)
	if !errors.Is(err, ErrUnsafeSpeculation) {
		t.Fatalf("branch-refined singleton should still require a mask, got %v", err)
	}
}

func TestCompileTimeConstantPointerOffsetIsAllowed(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpMov64, Dst: 2, Imm: 5, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	if err := Verify(p, cfg); err != nil {
		t.Fatalf("compile-time constant offset should verify: %v", err)
	}
}

func TestMapValuePointerAccess(t *testing.T) {
	cfg := testConfig()
	mp, err := PointerValue(PTR_TO_MAP_VALUE, cfg.MapValue, ScalarConst64(0))
	if err != nil {
		t.Fatal(err)
	}
	cfg = cfg.WithRegister(2, mp)
	p := []Instruction{
		{Op: OpStx, Dst: 2, Src: 0, Off: 0, Size: 8},
		{Op: OpLdx, Dst: 0, Src: 2, Off: 8, Size: 4},
		{Op: OpExit},
	}
	rep, err := Analyze(p, cfg)
	if err != nil {
		t.Fatal(err)
	}
	if len(rep.Accesses) != 2 || rep.Accesses[0].Kind != PTR_TO_MAP_VALUE {
		t.Fatalf("unexpected map accesses: %+v", rep.Accesses)
	}
}

func TestBoundedBackedgeConverges(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpMov64, Dst: 2, Imm: 0, Immediate: true},
		{Op: OpAdd64, Dst: 2, Imm: 1, Immediate: true},
		{Op: OpJlt64, Dst: 2, Imm: 5, Off: -2, Immediate: true},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	rep, err := Analyze(p, cfg)
	if err != nil {
		t.Fatal(err)
	}
	if len(rep.Backedges) != 1 || rep.Backedges[0] != (Backedge{From: 2, To: 1}) {
		t.Fatalf("unexpected backedges: %+v", rep.Backedges)
	}
}

func TestNonConvergentBackedgeRejected(t *testing.T) {
	cfg := testConfig()
	cfg.MaxStatesPerPC = 2
	p := []Instruction{
		{Op: OpMov64, Dst: 2, Imm: 0, Immediate: true},
		{Op: OpAdd64, Dst: 2, Imm: 1, Immediate: true},
		{Op: OpJlt64, Dst: 2, Imm: 100, Off: -2, Immediate: true},
		{Op: OpExit},
	}
	err := Verify(p, cfg)
	if !errors.Is(err, ErrNonConvergent) {
		t.Fatalf("expected ErrNonConvergent, got %v", err)
	}
}

func TestCVE20208835Style32BitTruncationBoundsDesync(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpMov64, Dst: 2, Imm: 0, Immediate: true},
		{Op: OpSub32, Dst: 2, Imm: 1, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	err := Verify(p, cfg)
	if !errors.Is(err, ErrOutOfBounds) {
		t.Fatalf("32/64-bit desynchronization should be rejected as OOB, got %v", err)
	}
}

func TestCVE20213490StyleSignedOverflowPointerOffset(t *testing.T) {
	cfg := testConfig()
	p := []Instruction{
		{Op: OpMov64, Dst: 2, Imm: math.MaxInt64, Immediate: true},
		{Op: OpAdd64, Dst: 2, Imm: 1, Immediate: true},
		{Op: OpAdd64, Dst: 1, Src: 2},
		{Op: OpLdx, Dst: 0, Src: 1, Size: 1},
		{Op: OpExit},
	}
	err := Verify(p, cfg)
	if !errors.Is(err, ErrOutOfBounds) {
		t.Fatalf("signed overflow should be rejected as OOB, got %v", err)
	}
}

func TestSigned32BranchTightensUnsignedView(t *testing.T) {
	s, err := ScalarRange(0, math.MaxUint32)
	if err != nil {
		t.Fatal(err)
	}
	zero := ScalarConst64(0)
	trueState, _, trueOK := refineOrdered(s, zero, 32, true, relLT)
	if !trueOK {
		t.Fatal("JSLT32 r2,0 has a feasible true branch")
	}
	if trueState.U32.Min < 0x80000000 {
		t.Fatalf("true branch did not require a negative int32: %+v", trueState.U32)
	}
	if trueState.U64.Min < 0x80000000 || trueState.U64.Max > math.MaxUint32 {
		t.Fatalf("true branch did not cross-reduce u64: %+v", trueState.U64)
	}

	falseState, _, falseOK := refineOrdered(s, zero, 32, true, relGE)
	if !falseOK {
		t.Fatal("JSLT32 false branch is feasible")
	}
	if falseState.S32.Min < 0 {
		t.Fatalf("false branch should force nonnegative int32: %+v", falseState.S32)
	}
}
