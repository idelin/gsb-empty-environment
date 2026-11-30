package ebpfverify

import (
	"errors"
	"fmt"
)

// Kind distinguishes scalar registers from the three supported pointer
// provenance classes.
type Kind uint8

const (
	KindScalar Kind = iota
	KindContextPointer
	KindMapValuePointer
	KindStackPointer
)

// Pointer-kind aliases matching the names used by kernel verifier code.
const (
	PTR_TO_CTX       = KindContextPointer
	PTR_TO_MAP_VALUE = KindMapValuePointer
	PTR_TO_STACK     = KindStackPointer
)

// Region describes a bounded memory object and the possible range of its
// object base. Offsets are always relative to the selected object, so the
// base range does not weaken relative-bounds checks.
type Region struct {
	BaseMin uint64
	BaseMax uint64
	Size    uint64
}

// NewRegion creates a region with one fixed base.
func NewRegion(base, size uint64) Region {
	return Region{BaseMin: base, BaseMax: base, Size: size}
}

func (r Region) valid() bool {
	if r.BaseMax < r.BaseMin {
		return false
	}
	return r.Size <= ^uint64(0)-r.BaseMax
}

// Pointer is an object-relative pointer. Offset is abstract, and SpecUnsafe
// records that an attacker-controlled scalar was added without a Spectre-v1
// power-of-two mask.
type Pointer struct {
	Kind       Kind
	Region     Region
	Offset     Scalar
	SpecUnsafe bool
}

// Value is the abstract contents of one register.
type Value struct {
	Kind   Kind
	Scalar Scalar
	Ptr    Pointer
}

// ScalarValue wraps a normalized scalar.
func ScalarValue(s Scalar) Value {
	return Value{Kind: KindScalar, Scalar: s}
}

// ConstValue returns a scalar constant.
func ConstValue(v uint64) Value {
	return ScalarValue(ScalarConst64(v))
}

// PointerValue wraps an object-relative pointer.
func PointerValue(kind Kind, region Region, offset Scalar) (Value, error) {
	if kind != KindContextPointer && kind != KindMapValuePointer && kind != KindStackPointer {
		return Value{}, fmt.Errorf("ebpfverify: invalid pointer kind %d", kind)
	}
	if !region.valid() {
		return Value{}, errors.New("ebpfverify: invalid pointer region")
	}
	offset, ok := normalizeScalar(offset)
	if !ok {
		return Value{}, ErrEmptyDomain
	}
	return Value{
		Kind: kind,
		Ptr: Pointer{
			Kind:       kind,
			Region:     region,
			Offset:     offset,
			SpecUnsafe: !offset.specSafe(),
		},
	}, nil
}

// Config configures the abstract machine and its three object regions.
type Config struct {
	Context  Region
	MapValue Region
	Stack    Region

	// Initial overrides register initialization. Unspecified registers are
	// full-width scalars; r1 defaults to the context pointer and r10 to the
	// one-past-end stack pointer when those regions are configured.
	Initial map[uint8]Value

	// MaxStatesPerPC bounds fixed-point visits at any instruction. Programs
	// whose bounded backedges do not converge within this budget are rejected.
	MaxStatesPerPC int

	// MaxSteps bounds total transfer-function applications.
	MaxSteps int
}

// DefaultConfig returns useful region sizes and convergence budgets.
func DefaultConfig() Config {
	return Config{
		Context:        NewRegion(0x100000, 64),
		MapValue:       NewRegion(0x200000, 256),
		Stack:          NewRegion(0x300000, 512),
		MaxStatesPerPC: 256,
		MaxSteps:       200000,
	}
}

// WithRegister returns a copy of c with one initial register overridden.
func (c Config) WithRegister(reg uint8, v Value) Config {
	out := c
	out.Initial = make(map[uint8]Value, len(c.Initial)+1)
	for k, v := range c.Initial {
		out.Initial[k] = v
	}
	out.Initial[reg] = v
	return out
}

func (cfg Config) validate() error {
	if cfg.Context.Size > 0 && !cfg.Context.valid() {
		return errors.New("ebpfverify: invalid context region")
	}
	if cfg.MapValue.Size > 0 && !cfg.MapValue.valid() {
		return errors.New("ebpfverify: invalid map-value region")
	}
	if cfg.Stack.Size > 0 && !cfg.Stack.valid() {
		return errors.New("ebpfverify: invalid stack region")
	}
	for reg, v := range cfg.Initial {
		if reg > 10 {
			return fmt.Errorf("ebpfverify: initial register r%d out of range", reg)
		}
		if v.Kind == KindScalar {
			if _, ok := normalizeScalar(v.Scalar); !ok {
				return fmt.Errorf("ebpfverify: initial r%d is an empty scalar", reg)
			}
			continue
		}
		if v.Kind != KindContextPointer && v.Kind != KindMapValuePointer && v.Kind != KindStackPointer {
			return fmt.Errorf("ebpfverify: initial r%d has invalid kind", reg)
		}
		if v.Kind != v.Ptr.Kind {
			return fmt.Errorf("ebpfverify: initial r%d has inconsistent pointer kind", reg)
		}
		if err := cfg.checkPointer(v.Ptr); err != nil {
			return fmt.Errorf("ebpfverify: initial r%d: %w", reg, err)
		}
	}
	if cfg.Stack.Size > 0 {
		if v, ok := cfg.Initial[10]; ok && v.Kind != KindStackPointer {
			return errors.New("ebpfverify: r10 must remain a stack pointer")
		}
	}
	if cfg.MaxStatesPerPC < 0 || cfg.MaxSteps < 0 {
		return errors.New("ebpfverify: negative convergence budget")
	}
	return nil
}

func (cfg Config) checkPointer(p Pointer) error {
	var region Region
	switch p.Kind {
	case KindContextPointer:
		region = cfg.Context
	case KindMapValuePointer:
		region = cfg.MapValue
	case KindStackPointer:
		region = cfg.Stack
	default:
		return errors.New("ebpfverify: unknown pointer kind")
	}
	if region.Size == 0 {
		return errors.New("ebpfverify: pointer refers to an unconfigured region")
	}
	if !p.Region.valid() {
		return errors.New("ebpfverify: invalid pointer region")
	}
	if p.Region.Size != region.Size {
		return errors.New("ebpfverify: pointer region size does not match configuration")
	}
	if p.Region.BaseMin < region.BaseMin || p.Region.BaseMax > region.BaseMax {
		return errors.New("ebpfverify: pointer base range is outside the configured region")
	}
	if _, ok := normalizeScalar(p.Offset); !ok {
		return ErrEmptyDomain
	}
	return nil
}

func (cfg Config) state0() (state, error) {
	var s state
	for reg := 0; reg <= 10; reg++ {
		s.regs[reg] = ScalarValue(ScalarUnknown())
	}
	if cfg.Context.Size > 0 {
		sv := ScalarValue(ScalarConst64(0))
		sv.Kind = KindContextPointer
		sv.Ptr = Pointer{
			Kind:   KindContextPointer,
			Region: cfg.Context,
			Offset: ScalarConst64(0),
		}
		s.regs[1] = sv
	}
	if cfg.Stack.Size > 0 {
		sv := ScalarValue(ScalarConst64(cfg.Stack.Size))
		sv.Kind = KindStackPointer
		sv.Ptr = Pointer{
			Kind:   KindStackPointer,
			Region: cfg.Stack,
			Offset: ScalarConst64(cfg.Stack.Size),
		}
		s.regs[10] = sv
	}
	for reg, v := range cfg.Initial {
		if v.Kind == KindScalar {
			normalized, ok := normalizeScalar(v.Scalar)
			if !ok {
				return state{}, ErrEmptyDomain
			}
			v.Scalar = normalized
		} else {
			offset, ok := normalizeScalar(v.Ptr.Offset)
			if !ok {
				return state{}, ErrEmptyDomain
			}
			v.Ptr.Offset = offset
			if !offset.specSafe() {
				v.Ptr.SpecUnsafe = true
			}
		}
		s.regs[reg] = v
	}
	return s, nil
}
