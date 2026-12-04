# ptan — Andersen Inclusion Points-To Analysis (C++17)

An embeddable, flow-insensitive, field-sensitive Andersen inclusion-based
points-to analysis library for static analyzers and compiler middle ends.
Standard library only; builds cleanly with
`-Wall -Wextra -Wconversion -Werror`.

## Features

- **Four pointer constraints** with a uniform location model:
  - `AddressOf` `p = &o`
  - `Copy`     `p = q` (inclusion edge `q -> p`)
  - `Load`     `p = *q` (dynamic edges `o -> p` for every `o ∈ pts(q)`)
  - `Store`    `*p = q` (dynamic edges `q -> o` for every `o ∈ pts(p)`)
- **Field-sensitive memory objects**: struct `GEP`
  (`p = &q->field_k`) resolves distinct `(base, field_index)` slots, while
  array GEPs fold every index onto one canonical element slot.
- **Sparse bitmap** (`ptan::SparseBitVector`, word-index map of 64-bit
  words) for every points-to set, with deterministic ascending iteration.
- **Worklist constraint-graph solver** with monotone set union, dynamic
  edge insertion for Load/Store/GEP rules, and immediate propagation along
  newly added edges.
- **Indirect call discovery**: when a function pointer's points-to set
  gains a registered function object, the call site automatically adds
  actual→formal parameter edges and a function-return→call-result edge.
- **Cycle elimination (Hardekopf–Lin style)**:
  - *Offline* SCC collapse (iterative Kosaraju + union-find) over the
    initial static `Copy` graph.
  - *Online* cycle detection: a cycle-closing edge triggers a full SCC
    sweep over the current collapsed graph; every nontrivial SCC is
    unioned in the DSU, merging points-to sets, outgoing edges and trigger
    indexes. No legal points-to relation is dropped.
- **Alias queries**: `NoAlias` / `MayAlias` / `MustAlias`, plus
  `pointsToEquivalent` and `verifyClosure()` (transitive closure /
  fixed-point constraint check).
- **Differential verification**: the test suite compares the optimized
  solver node-by-node against an independent naive chaotic fixed-point
  oracle (`tests/naive_solver.hpp`) on hand-built scenarios and 500
  deterministic randomized programs — exact 1:1 points-to set equality.

## Layout

- `include/ptan/SparseBitVector.h` — sparse bitmap.
- `include/ptan/Program.h` — node/constraint/function model and builder.
- `include/ptan/Analysis.h` — solver, alias API, stats, closure report.
- `src/Analysis.cpp` — worklist solver, SCC/DSU cycle elimination.
- `tests/` — unit, scenario and differential/fuzz tests + naive oracle.
- `examples/demo.cpp` — end-to-end embedding example.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Or run the test binary directly; an optional name substring filters tests:

```sh
./build/ptan_tests                 # all tests
./build/ptan_tests online_dynamic  # only tests whose name contains it
./build/ptan_demo
```

The strict warning flags are applied to every target, so a warning is a
build failure.

## Embedding API sketch

```cpp
#include "ptan/Analysis.h"

ptan::Program prog;
ptan::NodeId s  = prog.declareStruct("S");
ptan::NodeId f0 = prog.field(s, 0);          // S.field_0
ptan::NodeId x  = prog.declareObject("X");
prog.addressOf(f0, x);                        // s.f0 = &x

ptan::NodeId q = prog.declareVar("q");
prog.addressOf(q, s);                          // q = &s
ptan::NodeId p = prog.declareVar("p");
prog.gepField(p, q, 0);                       // p = &q->field_0
ptan::NodeId t = prog.declareVar("t");
prog.load(t, p);                              // t = *p

ptan::Analysis analysis(prog);
analysis.run();

for (ptan::NodeId target : analysis.pointsToList(t)) { /* ... */ }
if (analysis.mustAlias(t, x_ptr)) { /* ... */ }
auto report = analysis.verifyClosure();       // report.ok == true
```

Function pointers use `declareFunctionVars`/`declareFunction` to register
the signature; function bodies are ordinary constraints on the parameter
and return nodes, and `Program::call(...)` wires call sites dynamically.

## Correctness notes

All collapse decisions identify nodes connected by real inclusion
constraints (SCC ⇒ equal final points-to sets). DSU merging only unions
current monotone subsets of the least fixed point, and points-to bits are
kept in the original node id space, so collapsed results remain exactly
comparable to a non-collapsed solver. `Analysis::verifyClosure()` re-checks
every constraint (including dynamically resolved Load/Store/GEP/Call
rules) against the final sets.
