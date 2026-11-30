package ebpfverify

import (
	"errors"
	"fmt"
)

var (
	ErrInvalidProgram     = errors.New("ebpfverify: invalid program")
	ErrTypeMismatch       = errors.New("ebpfverify: register type mismatch")
	ErrOutOfBounds        = errors.New("ebpfverify: memory access may be out of bounds")
	ErrUnsafeSpeculation  = errors.New("ebpfverify: unsafe speculative pointer offset")
	ErrNonConvergent      = errors.New("ebpfverify: bounded backedge did not converge")
	ErrEmptyState         = errors.New("ebpfverify: infeasible state")
	ErrUnsupportedFeature = errors.New("ebpfverify: unsupported instruction")
)

// VerifyError locates a verification failure by instruction index.
type VerifyError struct {
	PC     int
	Err    error
	Detail string
}

func (e *VerifyError) Error() string {
	if e.Detail == "" {
		return fmt.Sprintf("instruction %d: %v", e.PC, e.Err)
	}
	return fmt.Sprintf("instruction %d: %v: %s", e.PC, e.Err, e.Detail)
}

func (e *VerifyError) Unwrap() error {
	return e.Err
}

func vErr(pc int, err error, format string, args ...any) error {
	return &VerifyError{PC: pc, Err: err, Detail: fmt.Sprintf(format, args...)}
}

// MemoryAccess records one proven memory access. MinOffset and MaxOffset are
// the worst-case start offsets relative to the selected object.
type MemoryAccess struct {
	PC        int
	Write     bool
	Kind      Kind
	Width     uint8
	MinOffset int64
	MaxOffset int64
}

// Backedge records a backward control-flow edge accepted by the fixed-point
// analysis.
type Backedge struct {
	From int
	To   int
}

// Report is the successful result of Analyze.
type Report struct {
	Accesses   []MemoryAccess
	Backedges  []Backedge
	Visits     map[int]int
	Steps      int
	MaxVisited int
}
