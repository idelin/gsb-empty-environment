# seccomp_bpf

An embeddable, **zero-dependency C++17** classic-BPF (`sock_filter`) verifier
and evaluator for container runtimes that load user-supplied Seccomp filters.
It mirrors the static checks and runtime semantics of the Linux kernel
seccomp BPF engine.

## Components

- `include/seccomp_bpf/seccomp_bpf.h` — self-contained ABI (`SockFilter`,
  `SeccompData`, BPF/Seccomp constants) and public API.
- `src/seccomp_bpf.cpp` — static verifier, evaluator and verdict merger.
- `tests/test_seccomp_bpf.cpp` — malformed-bytecode, semantics and
  multi-filter stack tests (no test framework dependency).

## Static verification (`verifyProgram`)

Every instruction is checked against the kernel-legal opcode set for each
class (`LD/LDX/ST/STX/ALU/JMP/RET/MISC`). The verifier additionally enforces:

- **Jumps** — no backward jumps and no out-of-bounds targets for both the
  unconditional (`BPF_JA`, 32-bit offset) and conditional (`jt/jf`) forms;
  control flow is therefore a DAG.
- **Arithmetic** — immediate divisor/modulus of zero is rejected
  (`BPF_DIV`/`BPF_MOD | BPF_K` with `k == 0`). A runtime `X`-source divisor
  of zero yields `0`, matching kernel behavior without trapping.
- **`seccomp_data` access** — `LD | W | ABS` offsets must be 4-byte aligned
  and fully inside the 64-byte structure (last valid offset `60`).
- **Scratch bank** — `M[0..15]` indices are range-checked, and a read of a
  scratch word that is not initialized on *every* reaching path is rejected
  via a forward must-be-initialized data-flow analysis (intersected at joins).
- **Termination** — every reachable execution path must end in a legal
  `BPF_RET`; unreachable instructions and falling off the program end fail.

Programs are bounded by `BPF_MAXINSNS` (4096).

## Evaluation and stacked filters

`evaluateProgram` verifies then interprets a filter over a `SeccompData`
carrying the syscall number, audit architecture, instruction pointer and the
six 64-bit arguments. `evaluateStack` runs several filters and combines their
verdicts with `mergeSeccompReturn` using strict kernel precedence:

```
KILL_PROCESS > KILL_THREAD > TRAP > ERRNO > USER_NOTIF > TRACE > LOG > ALLOW
```

Precedence reproduces the kernel's signed-32-bit action ordering (so
`KILL_PROCESS = 0x80000000` is the most severe). For equal severity the
smallest 16-bit return data is retained. Any malformed filter in a stack is
reported with its index in `EvalResult::filter_index`.

## Notes on compatibility

- Only the 32-bit `BPF_W | ABS` data load is accepted, matching the kernel
  seccomp checker; `BPF_H`/`BPF_B` absolute loads are rejected as invalid
  opcodes.
- `BPF_MISC` supports the register moves `TAX`/`TXA`; any other MISC opcode
  is rejected.

## Build and test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library builds as a static `seccomp_bpf` target; only the C++17 standard
library is used.
