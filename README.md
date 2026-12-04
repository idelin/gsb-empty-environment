# GVN-PRE SSA IR Optimizer

A zero-dependency C++17 library for embedding a global value numbering
and partial redundancy elimination pass into an SSA IR optimizer. The
project includes a small IR, a semantic interpreter with instruction
counting, a strict-warning build, and deterministic semantic tests for
diamonds, loops, phi translation, edge splitting, and guarded division.

## Build and Test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j2
ctest --test-dir build --output-on-failure
./build/gvn_pre_demo
```

The library and test/example targets compile with
`-Wall -Wextra -Wconversion -Werror -Wpedantic`.

AddressSanitizer and UndefinedBehaviorSanitizer were also run:

```bash
cmake -S . -B build-asan \
  -DCMAKE_BUILD_TYPE=Debug \
  -DCMAKE_CXX_FLAGS="-fsanitize=address,undefined -fno-omit-frame-pointer"
cmake --build build-asan -j2
ASAN_OPTIONS=detect_leaks=0 ./build-asan/gvn_pre_tests
```

## Layout

- `include/gvn_pre/IR.hpp`: SSA CFG, instructions, phi nodes, expression keys,
  constant folding, and IR builder helpers.
- `include/gvn_pre/Optimizer.hpp`: public optimizer and analysis reports.
- `include/gvn_pre/Interpreter.hpp`: IR interpreter, opcode counts, dynamic
  instruction counters, and division-by-zero trap reporting.
- `src/Optimizer.cpp`: dominator analysis, scoped hash-table GVN,
  anticipation dataflow, PHI translation, safe insertion, and elimination.
- `tests/test_optimizer.cpp`: semantic and reduction tests.
- `examples/basic_usage.cpp`: embeddable API example.

## IR Model

Each `gvnpre::Function` contains blocks. A block contains phi nodes first,
ordinary instructions next, and one terminator (`return`, unconditional
branch, or conditional branch). All value IDs share one SSA namespace;
phi incoming entries name the predecessor block from which the value arrives.

`ExprKey` canonicalizes an opcode and operand IDs. For `+`, `*`, `&`, and
`|`, operands are sorted by value ID so swapped operands share one number.
Constants carry their literal in the key and are folded when both operands
are constant. Identity phis of the form `phi(v, v)` are replaced by `v`.

## GVN

`runScopedGvn` first computes dominator sets, immediate dominators, and the
dominator-tree preorder. It then walks the dominator tree with enter/exit
events and maintains a stack of scoped hash tables. A lookup searches the
current block scope and all dominator ancestor scopes.

For every instruction the pass:

1. resolves prior aliases;
2. constant-folds eligible constant expressions;
3. canonicalizes commutative expressions;
4. reuses a scoped leader when the key already exists;
5. otherwise inserts the instruction as the leader;
6. records `AVAIL_OUT[B]` as the visible key-to-leader snapshot at block exit;
7. rewrites all uses and removes redundant instructions and identity phis.

## Anticipation and PHI Translation

`computeAnticipation` solves the backward dataflow equations over repeated
reverse-postorder sweeps:

```text
OUT[B] = intersection over successors S of
           PHI-translate(B -> S, ANTIC_IN[S])
IN[B]  = local expressions(B) union OUT[B]
```

When an expression in successor block `S` uses a result defined by a phi in
`S`, `PHI-translate` replaces that phi result with the incoming value for the
specific predecessor `B`. The resulting key is canonicalized again in the
predecessor namespace. The public report exposes `anticIn`, `anticOut`, and
`localExpressions` for every block.

## PRE Insertion and Elimination

The optimization loop runs GVN, recomputes anticipation, and applies one
safe PRE rewrite before repeating. For a surviving expression occurrence in
block `B`, each predecessor edge is translated into the predecessor namespace
and checked against `AVAIL_OUT`.

A rewrite is selected only when:

- at least one predecessor already has an available leader;
- at least one predecessor lacks the value;
- all trapping divisions are proven safe on every inserted edge;
- the insertion point is a precise edge whose sole successor is `B`.

For a missing predecessor edge the engine either appends the translated
computation to an unconditional predecessor block or splits a conditional
edge into a dedicated block. It then creates a new phi in `B`, joins existing
leaders with newly inserted values, rewrites all uses of the old instruction
result to the new phi, and removes the redundant instruction.

### Safety Rules

- Conditional predecessor edges are split before insertion, so an inserted
  operation cannot execute on an unrelated outgoing path.
- Every inserted block has exactly one successor: the block containing the
  eliminated occurrence. Thus each inserted computation replaces one
  computation that would otherwise execute at the target; available edges
  only remove a duplicate.
- Natural loops and back edges are analyzed and counted. The precise-edge
  replacement does not add a new computation on a path that did not already
  reach the eliminated occurrence.
- `Div` is PRE-eligible only when the divisor is a nonzero constant or a
  propagated non-zero fact proves it on the insertion edge. The analyzer
  recognizes `divisor != 0` guards and propagates edge facts through the CFG.
  An unproven division candidate is skipped and remains unchanged.

## Semantic and Reduction Verification

The test interpreter runs both the copied input IR and the optimized IR with
the same arguments and compares return values, traps, and execution counts.

Representative Debug-build results from the included suite are:

| Case | Result |
| --- | --- |
| Four-expression partial diamond, path with the precomputing arm | ordinary IR instructions `13 -> 9`; both flags and numeric matrices match |
| PHI-operand diamond | PHI translation produces the predecessor expression; `10 + common` and `20 + common` paths match |
| Conditional edge split | split edge and cold return paths match; one edge is split and one insertion/phi is created |
| Guarded division diamond | protected `42 / 2` returns `21`; precomputing path division count `2 -> 1`; `denominator = 0` takes the guard error path and executes no division |
| Unguarded division diamond | PRE skips the unsafe division; nonzero results match and zero still traps with `division by zero` before and after |
| Loop invariant GVN, `n = 4` | all counted IR instructions `68 -> 52`; return is `31 * n` across `n = 0,1,2,4,7` |
| Inner-loop partial redundancy, `n = 4` | ordinary instructions `59 -> 51`; return `124`; all tested bounds match |
| Loop-carried phi PRE, `n = 4` | ordinary instructions `21 -> 20`; return `14`; bounds `0,1,2,4,8` match |

`Interpreter::Result::ordinaryInstructions` counts executed
`Instruction` nodes (constants and arithmetic/compare/divide operations).
`phiSelections` and `terminators` are reported separately, and
`allIRInstructions()` includes them. This distinction keeps SSA merge nodes
from being mistaken for redundant computational work while still exposing
the complete dynamic IR instruction count.

## Embedding

```cpp
#include "gvn_pre/Optimizer.hpp"
#include "gvn_pre/Interpreter.hpp"
#include <vector>

gvnpre::Function function = buildYourSSAIR();
gvnpre::OptimizeStats stats = gvnpre::optimizeFunction(function);

gvnpre::Interpreter interpreter(function);
gvnpre::Interpreter::Result result =
    interpreter.run(std::vector<int64_t>{arg0, arg1});
```

The library has no third-party dependencies and only uses the C++17 standard
library.
