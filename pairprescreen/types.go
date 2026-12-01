package pairprescreen

import "math/big"

const maxDictionaryEntries = 48

type NullInt64 struct {
	Value int64
	Valid bool
}

type Operand interface {
	operandNode()
}

type ColumnRef struct {
	Index int
}

type Constant struct {
	Value NullInt64
}

func (ColumnRef) operandNode() {}
func (Constant) operandNode()  {}

type Pred interface {
	predNode()
}

type And struct {
	Items []Pred
}

type Or struct {
	Items []Pred
}

type Not struct {
	Inner Pred
}

type Equal struct {
	Left  Operand
	Right Operand
}

type LessThan struct {
	Left  Operand
	Right Operand
}

type IsNull struct {
	Operand Operand
}

func (And) predNode()      {}
func (Or) predNode()       {}
func (Not) predNode()      {}
func (Equal) predNode()    {}
func (LessThan) predNode() {}
func (IsNull) predNode()   {}

type ColumnPage struct {
	Dictionary  []NullInt64
	Frequencies []uint64
}

type PageHeader struct {
	Rows        uint64
	Left        ColumnPage
	Right       ColumnPage
	JointBounds []JointBound
}

type JointBound struct {
	LeftValue  NullInt64
	RightValue NullInt64
	Min        uint64
	Max        uint64
}

type SparseJointCount struct {
	LeftValue  NullInt64
	RightValue NullInt64
	Count      uint64
}

type Result struct {
	Rows        uint64
	MinSelected uint64
	MaxSelected uint64
	MinTable    []SparseJointCount
	MaxTable    []SparseJointCount
}

type CutProof struct {
	ResidualTotal   *big.Int
	SourceSideLeft  []int
	SourceSideRight []int
	CutCapacity     *big.Int
	Required        *big.Int
}

type Infeasibility struct {
	Kind   string
	Reason string
	Proof  *CutProof
}

func (e *Infeasibility) Error() string {
	if e == nil {
		return "pairprescreen: infeasible"
	}
	return "pairprescreen: " + e.Kind + ": " + e.Reason
}

const (
	kindEmptyIntersection  = "empty-intersection"
	kindLowerExceedsMargin = "lower-exceeds-margin"
	kindResidualCut        = "residual-cut"
)
