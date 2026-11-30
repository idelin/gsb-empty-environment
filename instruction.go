package ebpfverify

// Op is the restricted eBPF operation set accepted by this package.
type Op uint8

const (
	OpMov64 Op = iota
	OpMov32
	OpAdd64
	OpAdd32
	OpSub64
	OpSub32
	OpAnd64
	OpAnd32
	OpOr64
	OpOr32
	OpXor64
	OpXor32
	OpLsh64
	OpLsh32
	OpRsh64
	OpRsh32
	OpArsh64
	OpArsh32
	OpJeq64
	OpJne64
	OpJgt64
	OpJge64
	OpJlt64
	OpJle64
	OpJsgt64
	OpJsge64
	OpJslt64
	OpJsle64
	OpJeq32
	OpJne32
	OpJgt32
	OpJge32
	OpJlt32
	OpJle32
	OpJsgt32
	OpJsge32
	OpJslt32
	OpJsle32
	OpLdx
	OpStx
	OpExit
)

// Readable aliases mirror the operation names used by the problem
// statement and by common eBPF assemblers.
const (
	MOV    = OpMov64
	ADD    = OpAdd64
	SUB    = OpSub64
	AND    = OpAnd64
	OR     = OpOr64
	XOR    = OpXor64
	LSH    = OpLsh64
	RSH    = OpRsh64
	ARSH   = OpArsh64
	JEQ    = OpJeq64
	JNE    = OpJne64
	JGT    = OpJgt64
	JGE    = OpJge64
	JLT    = OpJlt64
	JLE    = OpJle64
	JSGT   = OpJsgt64
	JSGE   = OpJsge64
	JSLT   = OpJslt64
	JSLE   = OpJsle64
	MOV64  = OpMov64
	MOV32  = OpMov32
	ADD64  = OpAdd64
	ADD32  = OpAdd32
	SUB64  = OpSub64
	SUB32  = OpSub32
	AND64  = OpAnd64
	AND32  = OpAnd32
	OR64   = OpOr64
	OR32   = OpOr32
	XOR64  = OpXor64
	XOR32  = OpXor32
	LSH64  = OpLsh64
	LSH32  = OpLsh32
	RSH64  = OpRsh64
	RSH32  = OpRsh32
	ARSH64 = OpArsh64
	ARSH32 = OpArsh32
	JEQ64  = OpJeq64
	JNE64  = OpJne64
	JGT64  = OpJgt64
	JGE64  = OpJge64
	JLT64  = OpJlt64
	JLE64  = OpJle64
	JSGT64 = OpJsgt64
	JSGE64 = OpJsge64
	JSLT64 = OpJslt64
	JSLE64 = OpJsle64
	JEQ32  = OpJeq32
	JNE32  = OpJne32
	JGT32  = OpJgt32
	JGE32  = OpJge32
	JLT32  = OpJlt32
	JLE32  = OpJle32
	JSGT32 = OpJsgt32
	JSGE32 = OpJsge32
	JSLT32 = OpJslt32
	JSLE32 = OpJsle32
	LDX    = OpLdx
	STX    = OpStx
	EXIT   = OpExit
)

// Instruction is an abstract, eBPF-shaped instruction. Imm is a full 64-bit
// constant; for ALU32 operations only its low 32 bits are observed. Offset is
// relative to the instruction after the jump. Memory accesses use Size bytes
// (1, 2, 4 or 8) and Off as the signed byte displacement.
type Instruction struct {
	Op        Op
	Dst       uint8
	Src       uint8
	Imm       int64
	Off       int16
	Size      uint8
	Immediate bool
}

// Program is a sequence of restricted eBPF instructions addressed by index.
type Program []Instruction

func (op Op) String() string {
	switch op {
	case OpMov64:
		return "mov64"
	case OpMov32:
		return "mov32"
	case OpAdd64:
		return "add64"
	case OpAdd32:
		return "add32"
	case OpSub64:
		return "sub64"
	case OpSub32:
		return "sub32"
	case OpAnd64:
		return "and64"
	case OpAnd32:
		return "and32"
	case OpOr64:
		return "or64"
	case OpOr32:
		return "or32"
	case OpXor64:
		return "xor64"
	case OpXor32:
		return "xor32"
	case OpLsh64:
		return "lsh64"
	case OpLsh32:
		return "lsh32"
	case OpRsh64:
		return "rsh64"
	case OpRsh32:
		return "rsh32"
	case OpArsh64:
		return "arsh64"
	case OpArsh32:
		return "arsh32"
	case OpJeq64:
		return "jeq64"
	case OpJne64:
		return "jne64"
	case OpJgt64:
		return "jgt64"
	case OpJge64:
		return "jge64"
	case OpJlt64:
		return "jlt64"
	case OpJle64:
		return "jle64"
	case OpJsgt64:
		return "jsgt64"
	case OpJsge64:
		return "jsge64"
	case OpJslt64:
		return "jslt64"
	case OpJsle64:
		return "jsle64"
	case OpJeq32:
		return "jeq32"
	case OpJne32:
		return "jne32"
	case OpJgt32:
		return "jgt32"
	case OpJge32:
		return "jge32"
	case OpJlt32:
		return "jlt32"
	case OpJle32:
		return "jle32"
	case OpJsgt32:
		return "jsgt32"
	case OpJsge32:
		return "jsge32"
	case OpJslt32:
		return "jslt32"
	case OpJsle32:
		return "jsle32"
	case OpLdx:
		return "ldx"
	case OpStx:
		return "stx"
	case OpExit:
		return "exit"
	default:
		return "op?"
	}
}

func (op Op) valid() bool {
	return op <= OpExit
}

func (op Op) isALU() bool {
	return op >= OpMov64 && op <= OpArsh32
}

func (op Op) isALU32() bool {
	switch op {
	case OpMov32, OpAdd32, OpSub32, OpAnd32, OpOr32, OpXor32,
		OpLsh32, OpRsh32, OpArsh32:
		return true
	default:
		return false
	}
}

func (op Op) isJump() bool {
	return op >= OpJeq64 && op <= OpJsle32
}

func (op Op) isJump32() bool {
	switch op {
	case OpJeq32, OpJne32, OpJgt32, OpJge32, OpJlt32, OpJle32,
		OpJsgt32, OpJsge32, OpJslt32, OpJsle32:
		return true
	default:
		return false
	}
}

func (op Op) isSignedJump() bool {
	switch op {
	case OpJsgt64, OpJsge64, OpJslt64, OpJsle64,
		OpJsgt32, OpJsge32, OpJslt32, OpJsle32:
		return true
	default:
		return false
	}
}

func (op Op) isEqualityJump() bool {
	switch op {
	case OpJeq64, OpJne64, OpJeq32, OpJne32:
		return true
	default:
		return false
	}
}
