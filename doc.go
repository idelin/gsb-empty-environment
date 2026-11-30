// Package ebpfverify implements a sound abstract interpreter for a restricted
// eBPF instruction set and proves worst-case memory accesses safe.
//
// Each scalar register is represented by the reduced product of a three-valued
// tnum (Value/Mask), unsigned and signed 64-bit intervals, and unsigned and
// signed low-32-bit intervals. ALU64 and ALU32 operations normalize all five
// views after every transfer. ALU32 results are explicitly zero-extended into
// the 64-bit views.
//
// Registers may instead hold PTR_TO_CTX, PTR_TO_MAP_VALUE or PTR_TO_STACK
// object-relative pointers. LDX/STX are accepted only when the worst-case
// effective offset plus access width lies within the configured object.
// Adding a non-constant scalar to a pointer also requires a preceding
// power-of-two-minus-one AND mask; otherwise the path is rejected with
// ErrUnsafeSpeculation. A scalar narrowed to a singleton by a branch is not a
// compile-time constant for this purpose (see Scalar.CompileConst).
//
// Control flow supports forward branches and bounded backedges. Branches
// refine both true and false successors in all relevant signed/unsigned
// views, and joins use sound interval/tnum hulls. Backedge fixed points are
// bounded by Config.MaxStatesPerPC and Config.MaxSteps; non-convergence is an
// error, never an acceptance.
//
// Analyze is the main entry point:
//
//	rep, err := ebpfverify.Analyze(program, cfg)
//
// A nil error means every reachable memory operation is proven in bounds and
// every speculative pointer offset is masked.
package ebpfverify
