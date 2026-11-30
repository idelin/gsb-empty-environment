package ebpfverify

import "math"

type state struct {
	regs [11]Value
}

// Analyze performs abstract interpretation over the restricted instruction
// set. A nil error means every reachable LDX/STX has been proven to stay
// inside its object and every speculative pointer arithmetic path is masked.
func Analyze(program []Instruction, cfg Config) (*Report, error) {
	if err := cfg.validate(); err != nil {
		return nil, err
	}
	if err := validateProgram(program); err != nil {
		return nil, err
	}

	init, err := cfg.state0()
	if err != nil {
		return nil, err
	}
	maxVisits := cfg.MaxStatesPerPC
	if maxVisits == 0 {
		maxVisits = 256
	}
	maxSteps := cfg.MaxSteps
	if maxSteps == 0 {
		maxSteps = 200000
	}

	rep := &Report{Visits: make(map[int]int)}
	work := map[int]state{0: init}
	queued := map[int]bool{0: true}
	queue := []int{0}
	step := 0
	sawExit := false
	accessSeen := make(map[MemoryAccess]bool)
	backedgeSeen := make(map[Backedge]bool)

	addState := func(pc int, s state) error {
		if pc < 0 || pc >= len(program) {
			return vErr(pc, ErrInvalidProgram, "control flow leaves the program without EXIT")
		}
		if old, ok := work[pc]; ok {
			merged := mergeStates(old, s)
			if merged == old {
				return nil
			}
			work[pc] = merged
		} else {
			work[pc] = s
		}
		if !queued[pc] {
			queued[pc] = true
			queue = append(queue, pc)
		}
		return nil
	}

	for len(queue) > 0 {
		pc := queue[0]
		queue = queue[1:]
		queued[pc] = false

		rep.Visits[pc]++
		if rep.Visits[pc] > maxVisits {
			return nil, vErr(pc, ErrNonConvergent, "state visit budget %d exhausted; backedge is not bounded enough", maxVisits)
		}
		if rep.Visits[pc] > rep.MaxVisited {
			rep.MaxVisited = rep.Visits[pc]
		}
		step++
		if step > maxSteps {
			return nil, vErr(pc, ErrNonConvergent, "step budget %d exhausted", maxSteps)
		}
		rep.Steps = step

		st := work[pc]
		in := program[pc]
		switch {
		case in.Op == OpExit:
			sawExit = true
		case in.Op.isJump():
			target := pc + 1 + int(in.Off)
			if target < 0 || target >= len(program) {
				return nil, vErr(pc, ErrInvalidProgram, "jump target %d is outside the program", target)
			}
			trueState, falseState, trueOK, falseOK, err := refineBranch(st, in)
			if err != nil {
				return nil, vErr(pc, err, "%s branch refinement", in.Op)
			}
			if trueOK {
				if err := addState(target, trueState); err != nil {
					return nil, err
				}
			}
			if falseOK {
				if err := addState(pc+1, falseState); err != nil {
					return nil, err
				}
			}
			if target <= pc {
				edge := Backedge{From: pc, To: target}
				if !backedgeSeen[edge] {
					backedgeSeen[edge] = true
					rep.Backedges = append(rep.Backedges, edge)
				}
			}
		case in.Op == OpLdx || in.Op == OpStx:
			next, access, err := transferMemory(st, in, pc)
			if err != nil {
				return nil, vErr(pc, err, "%s size=%d", in.Op, in.Size)
			}
			if !accessSeen[access] {
				accessSeen[access] = true
				rep.Accesses = append(rep.Accesses, access)
			}
			if err := addState(pc+1, next); err != nil {
				return nil, err
			}
		case in.Op.isALU():
			next, err := transferALU(st, in)
			if err != nil {
				return nil, vErr(pc, err, "%s dst=r%d src=%d", in.Op, in.Dst, in.Src)
			}
			if err := addState(pc+1, next); err != nil {
				return nil, err
			}
		default:
			return nil, vErr(pc, ErrUnsupportedFeature, "%s", in.Op)
		}
	}
	if !sawExit {
		return nil, vErr(0, ErrInvalidProgram, "no reachable EXIT")
	}
	return rep, nil
}

// Verify is the error-only convenience entry point.
func Verify(program []Instruction, cfg Config) error {
	_, err := Analyze(program, cfg)
	return err
}

func validateProgram(program []Instruction) error {
	if len(program) == 0 {
		return vErr(0, ErrInvalidProgram, "empty program")
	}
	for pc, in := range program {
		if !in.Op.valid() {
			return vErr(pc, ErrUnsupportedFeature, "unknown opcode %d", in.Op)
		}
		if in.Op.isJump() {
			if in.Dst > 10 || (!in.Immediate && in.Src > 10) {
				return vErr(pc, ErrInvalidProgram, "register index out of range")
			}
			target := pc + 1 + int(in.Off)
			if target < 0 || target >= len(program) {
				return vErr(pc, ErrInvalidProgram, "jump target %d is outside the program", target)
			}
			continue
		}
		switch in.Op {
		case OpExit:
			continue
		case OpLdx, OpStx:
			if in.Dst > 10 || in.Src > 10 {
				return vErr(pc, ErrInvalidProgram, "register index out of range")
			}
			if in.Size != 1 && in.Size != 2 && in.Size != 4 && in.Size != 8 {
				return vErr(pc, ErrInvalidProgram, "invalid memory width %d", in.Size)
			}
			if in.Op == OpLdx && in.Dst == 10 {
				return vErr(pc, ErrInvalidProgram, "r10 is read-only")
			}
			continue
		default:
			if !in.Op.isALU() {
				return vErr(pc, ErrUnsupportedFeature, "%s", in.Op)
			}
			if in.Dst > 10 || (!in.Immediate && in.Src > 10) {
				return vErr(pc, ErrInvalidProgram, "register index out of range")
			}
			if in.Dst == 10 {
				return vErr(pc, ErrInvalidProgram, "r10 is read-only")
			}
		}
	}
	return nil
}

func mergeStates(a, b state) state {
	var out state
	for i := range out.regs {
		out.regs[i] = mergeValues(a.regs[i], b.regs[i])
	}
	return out
}

func mergeValues(a, b Value) Value {
	if a.Kind == KindScalar && b.Kind == KindScalar {
		s, ok := mergeScalars(a.Scalar, b.Scalar)
		if !ok {
			return ScalarValue(ScalarUnknown())
		}
		return ScalarValue(s)
	}
	if a.Kind != KindScalar && a.Kind == b.Kind {
		if a.Ptr.Region.Size == b.Ptr.Region.Size {
			off, ok := mergeScalars(a.Ptr.Offset, b.Ptr.Offset)
			if ok {
				return Value{
					Kind: a.Kind,
					Ptr: Pointer{
						Kind: a.Kind,
						Region: Region{
							BaseMin: minU64(a.Ptr.Region.BaseMin, b.Ptr.Region.BaseMin),
							BaseMax: maxU64(a.Ptr.Region.BaseMax, b.Ptr.Region.BaseMax),
							Size:    a.Ptr.Region.Size,
						},
						Offset:     off,
						SpecUnsafe: a.Ptr.SpecUnsafe || b.Ptr.SpecUnsafe,
					},
				}
			}
		}
	}
	// A pointer-to-union or a pointer/scalar join is represented by scalar top.
	// This can only reduce precision; memory operations through the result are
	// rejected as type errors.
	return ScalarValue(ScalarUnknown())
}

func transferALU(st state, in Instruction) (state, error) {
	next := st
	dst := st.regs[in.Dst]

	if in.Op == OpMov64 || in.Op == OpMov32 {
		var src Value
		if in.Immediate {
			src = ScalarValue(ScalarConst64(uint64(in.Imm)))
		} else {
			src = st.regs[in.Src]
		}
		if src.Kind != KindScalar {
			if in.Op == OpMov64 {
				if in.Immediate {
					return state{}, ErrTypeMismatch
				}
				next.regs[in.Dst] = src
				return next, nil
			}
			return state{}, ErrTypeMismatch
		}
		if dst.Kind != KindScalar {
			return state{}, ErrTypeMismatch
		}
		if in.Op == OpMov32 {
			out, ok := truncate32(src.Scalar)
			if !ok {
				return state{}, ErrEmptyState
			}
			next.regs[in.Dst] = ScalarValue(out)
		} else {
			next.regs[in.Dst] = src
		}
		return next, nil
	}

	var src Value
	if in.Immediate {
		src = ScalarValue(ScalarConst64(uint64(in.Imm)))
	} else {
		src = st.regs[in.Src]
	}

	if in.Op.isALU32() {
		if dst.Kind != KindScalar || src.Kind != KindScalar {
			return state{}, ErrTypeMismatch
		}
		out, ok := evalALU32(in.Op, dst.Scalar, src.Scalar)
		if !ok {
			return state{}, ErrEmptyState
		}
		out.CompileConst = dst.Scalar.CompileConst && src.Scalar.CompileConst
		if (in.Op == OpAnd32) && isMaskOp(in.Op, src.Scalar) {
			out.SpecMasked = true
		}
		next.regs[in.Dst] = ScalarValue(out)
		return next, nil
	}

	switch in.Op {
	case OpAdd64, OpSub64:
		if dst.Kind != KindScalar && src.Kind != KindScalar {
			return state{}, ErrTypeMismatch
		}
		if dst.Kind == KindScalar && src.Kind != KindScalar {
			if in.Op != OpAdd64 {
				return state{}, ErrTypeMismatch
			}
			p, err := addPointer(src.Ptr, dst.Scalar, false)
			if err != nil {
				return state{}, err
			}
			next.regs[in.Dst] = p
			return next, nil
		}
		if dst.Kind != KindScalar {
			if src.Kind != KindScalar {
				return state{}, ErrTypeMismatch
			}
			p, err := addPointer(dst.Ptr, src.Scalar, in.Op == OpSub64)
			if err != nil {
				return state{}, err
			}
			next.regs[in.Dst] = p
			return next, nil
		}
		// Scalar + scalar.
		if src.Kind != KindScalar {
			return state{}, ErrTypeMismatch
		}
	default:
		if dst.Kind != KindScalar || src.Kind != KindScalar {
			return state{}, ErrTypeMismatch
		}
	}

	out, ok := evalALU64(in.Op, dst.Scalar, src.Scalar)
	if !ok {
		return state{}, ErrEmptyState
	}
	out.CompileConst = dst.Scalar.CompileConst && src.Scalar.CompileConst
	if in.Op == OpAnd64 && isMaskOp(in.Op, src.Scalar) {
		out.SpecMasked = true
	}
	next.regs[in.Dst] = ScalarValue(out)
	return next, nil
}

func addPointer(p Pointer, scalar Scalar, subtract bool) (Value, error) {
	var off Scalar
	var ok bool
	if subtract {
		off, ok = evalSub64(p.Offset, scalar)
	} else {
		off, ok = evalAdd64(p.Offset, scalar)
	}
	if !ok {
		return Value{}, ErrEmptyState
	}
	off.CompileConst = p.Offset.CompileConst && scalar.CompileConst
	return Value{
		Kind: p.Kind,
		Ptr: Pointer{
			Kind:       p.Kind,
			Region:     p.Region,
			Offset:     off,
			SpecUnsafe: p.SpecUnsafe || !scalar.specSafe(),
		},
	}, nil
}

func isMaskOp(op Op, s Scalar) bool {
	if !s.CompileConst {
		return false
	}
	c, ok := s.IsConstant()
	if !ok {
		return false
	}
	if op == OpAnd32 {
		c &= u32Mask
	}
	return isPow2MinusOne(c)
}

func transferMemory(st state, in Instruction, pc int) (state, MemoryAccess, error) {
	var ptr Value
	if in.Op == OpLdx {
		ptr = st.regs[in.Src]
	} else {
		ptr = st.regs[in.Dst]
	}
	if ptr.Kind == KindScalar || ptr.Kind != ptr.Ptr.Kind {
		return state{}, MemoryAccess{}, ErrTypeMismatch
	}
	if in.Op == OpStx && st.regs[in.Src].Kind != KindScalar {
		return state{}, MemoryAccess{}, ErrTypeMismatch
	}
	access, err := checkMemoryAccess(pc, ptr.Ptr, in.Size, in.Op == OpStx, in.Off)
	if err != nil {
		return state{}, MemoryAccess{}, err
	}

	next := st
	if in.Op == OpLdx {
		loaded, err := ScalarUnknownWidth(in.Size)
		if err != nil {
			return state{}, MemoryAccess{}, err
		}
		next.regs[in.Dst] = ScalarValue(loaded)
	}
	return next, access, nil
}

func checkMemoryAccess(pc int, p Pointer, width uint8, write bool, off int16) (MemoryAccess, error) {
	if p.SpecUnsafe {
		return MemoryAccess{}, ErrUnsafeSpeculation
	}
	if p.Region.Size < uint64(width) {
		return MemoryAccess{}, ErrOutOfBounds
	}
	minOff, ok := addInt64(int64(off), p.Offset.S64.Min)
	if !ok {
		return MemoryAccess{}, ErrOutOfBounds
	}
	maxOff, ok := addInt64(int64(off), p.Offset.S64.Max)
	if !ok {
		return MemoryAccess{}, ErrOutOfBounds
	}
	// The offset ends are already sorted.
	if minOff > maxOff {
		minOff, maxOff = maxOff, minOff
	}
	last := p.Region.Size - uint64(width)
	if minOff < 0 || maxOff < 0 || uint64(maxOff) > last {
		return MemoryAccess{}, vErr(pc, ErrOutOfBounds,
			"offset range [%d,%d]+%d bytes exceeds [0,%d]", minOff, maxOff, width, p.Region.Size)
	}
	return MemoryAccess{
		PC:        pc,
		Write:     write,
		Kind:      p.Kind,
		Width:     width,
		MinOffset: minOff,
		MaxOffset: maxOff,
	}, nil
}

func addInt64(a int64, b int64) (int64, bool) {
	if b > 0 && a > math.MaxInt64-b {
		return 0, false
	}
	if b < 0 && a < math.MinInt64-b {
		return 0, false
	}
	return a + b, true
}

type relation uint8

const (
	relEQ relation = iota
	relNE
	relGT
	relGE
	relLT
	relLE
)

func (r relation) complement() relation {
	switch r {
	case relEQ:
		return relNE
	case relNE:
		return relEQ
	case relGT:
		return relLE
	case relGE:
		return relLT
	case relLT:
		return relGE
	case relLE:
		return relGT
	default:
		panic("invalid relation")
	}
}

func refineBranch(st state, in Instruction) (state, state, bool, bool, error) {
	width := uint8(64)
	if in.Op.isJump32() {
		width = 32
	}
	var b Scalar
	if in.Immediate {
		if width == 32 {
			b = ScalarConst64(uint64(uint32(in.Imm)))
		} else {
			b = ScalarConst64(uint64(in.Imm))
		}
	} else {
		if st.regs[in.Src].Kind != KindScalar {
			return state{}, state{}, false, false, ErrTypeMismatch
		}
		b = st.regs[in.Src].Scalar
	}
	if st.regs[in.Dst].Kind != KindScalar {
		return state{}, state{}, false, false, ErrTypeMismatch
	}
	a := st.regs[in.Dst].Scalar

	if !in.Immediate && in.Dst == in.Src {
		always := false
		switch in.Op {
		case OpJeq64, OpJeq32, OpJge64, OpJge32, OpJle64, OpJle32:
			always = true
		case OpJne64, OpJne32, OpJgt64, OpJgt32, OpJlt64, OpJlt32,
			OpJsgt64, OpJsgt32, OpJslt64, OpJslt32:
			always = false
		case OpJsge64, OpJsge32, OpJsle64, OpJsle32:
			always = true
		}
		if always {
			return st, state{}, true, false, nil
		}
		return state{}, st, false, true, nil
	}

	rel, signed := jumpRelation(in.Op)
	trueState, trueOK := refineRelation(st, in.Dst, in.Src, in, a, b, width, signed, rel)
	falseState, falseOK := refineRelation(st, in.Dst, in.Src, in, a, b, width, signed, rel.complement())
	return trueState, falseState, trueOK, falseOK, nil
}

func jumpRelation(op Op) (relation, bool) {
	signed := op.isSignedJump()
	switch op {
	case OpJeq64, OpJeq32:
		return relEQ, signed
	case OpJne64, OpJne32:
		return relNE, signed
	case OpJgt64, OpJgt32, OpJsgt64, OpJsgt32:
		return relGT, signed
	case OpJge64, OpJge32, OpJsge64, OpJsge32:
		return relGE, signed
	case OpJlt64, OpJlt32, OpJslt64, OpJslt32:
		return relLT, signed
	default: // JLE and JSLE variants
		return relLE, signed
	}
}

func refineRelation(st state, dst, src uint8, in Instruction, a, b Scalar, width uint8, signed bool, rel relation) (state, bool) {
	switch rel {
	case relEQ:
		a2, b2, ok := refineEquality(a, b, width)
		if !ok {
			return state{}, false
		}
		return applyRefined(st, dst, src, in.Immediate, a2, b2), true
	case relNE:
		a2, b2, ok := refineNotEqual(a, b, width)
		if !ok {
			return state{}, false
		}
		return applyRefined(st, dst, src, in.Immediate, a2, b2), true
	default:
		a2, b2, ok := refineOrdered(a, b, width, signed, rel)
		if !ok {
			return state{}, false
		}
		return applyRefined(st, dst, src, in.Immediate, a2, b2), true
	}
}

func applyRefined(st state, dst, src uint8, immediate bool, a, b Scalar) state {
	out := st
	out.regs[dst] = ScalarValue(a)
	if !immediate {
		out.regs[src] = ScalarValue(b)
	}
	return out
}

func refineEquality(a, b Scalar, width uint8) (Scalar, Scalar, bool) {
	if width == 64 {
		lo := maxU64(a.U64.Min, b.U64.Min)
		hi := minU64(a.U64.Max, b.U64.Max)
		if lo > hi {
			return Scalar{}, Scalar{}, false
		}
		tn, ok := meetTnum(a.TNUM, b.TNUM)
		if !ok {
			return Scalar{}, Scalar{}, false
		}
		a2 := a
		a2.TNUM = tn
		a2.U64 = U64Range{Min: lo, Max: hi}
		a2, ok = normalizeScalar(a2)
		if !ok {
			return Scalar{}, Scalar{}, false
		}
		b2 := b
		b2.TNUM = tn
		b2.U64 = U64Range{Min: lo, Max: hi}
		b2, ok = normalizeScalar(b2)
		return a2, b2, ok
	}
	lo := maxU32(a.U32.Min, b.U32.Min)
	hi := minU32(a.U32.Max, b.U32.Max)
	if lo > hi {
		return Scalar{}, Scalar{}, false
	}
	tl, ok := meetTnum(tnumLow32(a.TNUM), tnumLow32(b.TNUM))
	if !ok {
		return Scalar{}, Scalar{}, false
	}
	tl, ok = meetTnum(tl, prefixTnum32(lo, hi))
	if !ok {
		return Scalar{}, Scalar{}, false
	}
	a2 := withLowTnum(a, tl)
	a2.U32 = U32Range{Min: lo, Max: hi}
	a2, ok = normalizeScalar(a2)
	if !ok {
		return Scalar{}, Scalar{}, false
	}
	b2 := withLowTnum(b, tl)
	b2.U32 = U32Range{Min: lo, Max: hi}
	b2, ok = normalizeScalar(b2)
	return a2, b2, ok
}

func withLowTnum(s Scalar, low Tnum) Scalar {
	s.TNUM = Tnum{
		Value: (s.TNUM.Value &^ u32Mask) | (low.Value & u32Mask),
		Mask:  (s.TNUM.Mask &^ u32Mask) | (low.Mask & u32Mask),
	}
	return s
}

func refineNotEqual(a, b Scalar, width uint8) (Scalar, Scalar, bool) {
	if _, _, possible := refineEquality(a, b, width); !possible {
		return a, b, true
	}
	if exactEqual(a, b, width) {
		return Scalar{}, Scalar{}, false
	}
	var okA, okB bool
	a2, b2 := a, b
	if width == 64 {
		if c, exact := a.IsConstant(); exact {
			a2 = a
			if b2, okB = trimU64NotEqual(b2, c); !okB {
				return Scalar{}, Scalar{}, false
			}
		}
		if c, exact := b.IsConstant(); exact {
			b2 = b
			if a2, okA = trimU64NotEqual(a2, c); !okA {
				return Scalar{}, Scalar{}, false
			}
		}
	} else {
		if c, exact := low32Exact(a); exact {
			a2 = a
			if b2, okB = trimU32NotEqual(b2, c); !okB {
				return Scalar{}, Scalar{}, false
			}
		}
		if c, exact := low32Exact(b); exact {
			b2 = b
			if a2, okA = trimU32NotEqual(a2, c); !okA {
				return Scalar{}, Scalar{}, false
			}
		}
	}
	if !okA && !okB {
		return a, b, true
	}
	return a2, b2, true
}

func exactEqual(a, b Scalar, width uint8) bool {
	if width == 64 {
		av, okA := a.IsConstant()
		bv, okB := b.IsConstant()
		return okA && okB && av == bv
	}
	av, okA := low32Exact(a)
	bv, okB := low32Exact(b)
	return okA && okB && av == bv
}

func low32Exact(s Scalar) (uint32, bool) {
	if s.U32.Min != s.U32.Max {
		return 0, false
	}
	return s.U32.Min, true
}

func trimU64NotEqual(s Scalar, c uint64) (Scalar, bool) {
	if s.U64.Min == s.U64.Max && s.U64.Min == c {
		return Scalar{}, false
	}
	if s.U64.Min == c {
		if c == math.MaxUint64 {
			return Scalar{}, false
		}
		return restrictU64(s, c+1, s.U64.Max)
	}
	if s.U64.Max == c {
		return restrictU64(s, s.U64.Min, c-1)
	}
	return s, true
}

func trimU32NotEqual(s Scalar, c uint32) (Scalar, bool) {
	if s.U32.Min == s.U32.Max && s.U32.Min == c {
		return Scalar{}, false
	}
	if s.U32.Min == c {
		if c == math.MaxUint32 {
			return Scalar{}, false
		}
		return restrictU32(s, c+1, s.U32.Max)
	}
	if s.U32.Max == c {
		return restrictU32(s, s.U32.Min, c-1)
	}
	return s, true
}

func refineOrdered(a, b Scalar, width uint8, signed bool, rel relation) (Scalar, Scalar, bool) {
	switch {
	case width == 64 && !signed:
		return refineOrderedU64(a, b, rel)
	case width == 32 && !signed:
		return refineOrderedU32(a, b, rel)
	case width == 64 && signed:
		return refineOrderedS64(a, b, rel)
	default:
		return refineOrderedS32(a, b, rel)
	}
}

func refineOrderedU64(a, b Scalar, rel relation) (Scalar, Scalar, bool) {
	aMin, aMax := a.U64.Min, a.U64.Max
	bMin, bMax := b.U64.Min, b.U64.Max
	impossible := false
	switch rel {
	case relGT:
		if bMin == math.MaxUint64 || aMax == 0 {
			impossible = true
		} else {
			aMin = maxU64(aMin, bMin+1)
			bMax = minU64(bMax, aMax-1)
		}
	case relGE:
		aMin = maxU64(aMin, bMin)
		bMax = minU64(bMax, aMax)
	case relLT:
		if bMax == 0 || aMin == math.MaxUint64 {
			impossible = true
		} else {
			aMax = minU64(aMax, bMax-1)
			bMin = maxU64(bMin, aMin+1)
		}
	case relLE:
		aMax = minU64(aMax, bMax)
		bMin = maxU64(bMin, aMin)
	default:
		return a, b, false
	}
	if impossible {
		return Scalar{}, Scalar{}, false
	}
	a2, okA := restrictU64(a, aMin, aMax)
	b2, okB := restrictU64(b, bMin, bMax)
	return a2, b2, okA && okB
}

func refineOrderedU32(a, b Scalar, rel relation) (Scalar, Scalar, bool) {
	aMin, aMax := a.U32.Min, a.U32.Max
	bMin, bMax := b.U32.Min, b.U32.Max
	impossible := false
	switch rel {
	case relGT:
		if bMin == math.MaxUint32 || aMax == 0 {
			impossible = true
		} else {
			aMin = maxU32(aMin, bMin+1)
			bMax = minU32(bMax, aMax-1)
		}
	case relGE:
		aMin = maxU32(aMin, bMin)
		bMax = minU32(bMax, aMax)
	case relLT:
		if bMax == 0 || aMin == math.MaxUint32 {
			impossible = true
		} else {
			aMax = minU32(aMax, bMax-1)
			bMin = maxU32(bMin, aMin+1)
		}
	case relLE:
		aMax = minU32(aMax, bMax)
		bMin = maxU32(bMin, aMin)
	default:
		return a, b, false
	}
	if impossible {
		return Scalar{}, Scalar{}, false
	}
	a2, okA := restrictU32(a, aMin, aMax)
	b2, okB := restrictU32(b, bMin, bMax)
	return a2, b2, okA && okB
}

func refineOrderedS64(a, b Scalar, rel relation) (Scalar, Scalar, bool) {
	aMin, aMax := a.S64.Min, a.S64.Max
	bMin, bMax := b.S64.Min, b.S64.Max
	impossible := false
	switch rel {
	case relGT:
		if bMin == math.MaxInt64 || aMax == math.MinInt64 {
			impossible = true
		} else {
			aMin = maxI64(aMin, bMin+1)
			bMax = minI64(bMax, aMax-1)
		}
	case relGE:
		aMin = maxI64(aMin, bMin)
		bMax = minI64(bMax, aMax)
	case relLT:
		if bMax == math.MinInt64 || aMin == math.MaxInt64 {
			impossible = true
		} else {
			aMax = minI64(aMax, bMax-1)
			bMin = maxI64(bMin, aMin+1)
		}
	case relLE:
		aMax = minI64(aMax, bMax)
		bMin = maxI64(bMin, aMin)
	default:
		return a, b, false
	}
	if impossible {
		return Scalar{}, Scalar{}, false
	}
	a2, okA := restrictS64(a, aMin, aMax)
	b2, okB := restrictS64(b, bMin, bMax)
	return a2, b2, okA && okB
}

func refineOrderedS32(a, b Scalar, rel relation) (Scalar, Scalar, bool) {
	aMin, aMax := a.S32.Min, a.S32.Max
	bMin, bMax := b.S32.Min, b.S32.Max
	impossible := false
	switch rel {
	case relGT:
		if bMin == math.MaxInt32 || aMax == math.MinInt32 {
			impossible = true
		} else {
			aMin = maxI32(aMin, bMin+1)
			bMax = minI32(bMax, aMax-1)
		}
	case relGE:
		aMin = maxI32(aMin, bMin)
		bMax = minI32(bMax, aMax)
	case relLT:
		if bMax == math.MinInt32 || aMin == math.MaxInt32 {
			impossible = true
		} else {
			aMax = minI32(aMax, bMax-1)
			bMin = maxI32(bMin, aMin+1)
		}
	case relLE:
		aMax = minI32(aMax, bMax)
		bMin = maxI32(bMin, aMin)
	default:
		return a, b, false
	}
	if impossible {
		return Scalar{}, Scalar{}, false
	}
	a2, okA := restrictS32(a, aMin, aMax)
	b2, okB := restrictS32(b, bMin, bMax)
	return a2, b2, okA && okB
}

func restrictU64(s Scalar, lo, hi uint64) (Scalar, bool) {
	if lo > hi {
		return Scalar{}, false
	}
	s.U64 = U64Range{Min: lo, Max: hi}
	var ok bool
	if s.TNUM, ok = meetTnum(s.TNUM, prefixTnum(lo, hi)); !ok {
		return Scalar{}, false
	}
	return normalizeScalar(s)
}

func restrictS64(s Scalar, lo, hi int64) (Scalar, bool) {
	if lo > hi {
		return Scalar{}, false
	}
	s.S64 = S64Range{Min: lo, Max: hi}
	return normalizeScalar(s)
}

func restrictU32(s Scalar, lo, hi uint32) (Scalar, bool) {
	if lo > hi {
		return Scalar{}, false
	}
	s.U32 = U32Range{Min: lo, Max: hi}
	var ok bool
	if s.TNUM, ok = meetTnumLow32(s.TNUM, prefixTnum32(lo, hi)); !ok {
		return Scalar{}, false
	}
	return normalizeScalar(s)
}

func restrictS32(s Scalar, lo, hi int32) (Scalar, bool) {
	if lo > hi {
		return Scalar{}, false
	}
	s.S32 = S32Range{Min: lo, Max: hi}
	return normalizeScalar(s)
}
