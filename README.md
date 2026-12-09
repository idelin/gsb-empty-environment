# GSB Generalized Gain Flow

A zero-third-party-dependency, embeddable C++20 solver for maximum net flow to a
sink in a directed generalized gain network. Every arc has a nonnegative
departure-end capacity `c_e` and a strictly positive finite gain `γ_e`; sending
`f_e` units at the tail delivers `γ_e f_e` units at the head.

The implementation is intended for repeated online solves on preconfigured
buffers. It uses residual-chain augmentation, SCC-based positive-gain cycle
discovery, gain-cycle-to-sink structures, log-domain bottleneck arithmetic,
explicit per-arc flows, and an independent certificate checker.

## Layout

- `include/gsb/generalized_gain_flow.hpp` — public C++20 API, reusable
  `Workspace`, `Solver`, and `verify_certificate`.
- `src/generalized_gain_flow.cpp` — solver and certificate implementation.
- `tests/test_main.cpp` — dependency-free assertion suite and randomized
  small-network invariants.
- `tests/smoke.cpp` — minimal executable examples.
- `benchmark/bench_farm.cpp` — deterministic 50,000-vertex / 200,000-arc
  benchmark with near-one critical rings, wide gain factors, absorption
  rings, zero-capacity arcs, parallel arcs, self-loops, and a large acyclic
  capacity/gain span.
- `CMakeLists.txt` — builds the static library, tests, smoke program, and
  benchmark.

## Build and verify

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/gsb_gain_bench --reps 9
./build/gsb_gain_smoke
```

The assertion suite contains 3,075 checks, including fixed gain-cycle and
source-path cases, near-one products, invalid-input rejection, workspace
reuse, edge classes, and 200 randomized small networks. The suite also runs
clean under AddressSanitizer + UndefinedBehaviorSanitizer on the provided
macOS/arm64 toolchain.

## Embedding example

```cpp
#include "gsb/generalized_gain_flow.hpp"

using namespace gsb::ggf;

std::vector<Arc> arcs = {
    {0, 1, 1.0, 2.0},
    {1, 2, 10.0, 1.0},
};

Workspace workspace(/*max_nodes=*/1024, /*max_arcs=*/4096);
Solver solver(workspace);

std::vector<double> flow(arcs.size(), 0.0);
std::vector<double> price(3, 1.0);

ProblemView problem{
    /*node_count=*/3,
    /*sink=*/2,
    /*source=*/-1,
    Mode::SinkConservation,
    arcs,
};

Stats stats;
Status status = solver.solve(problem, flow, price, {}, Options{}, &stats);
CertificateReport certificate = verify_certificate(problem, flow, price);
```

Construct `Workspace` once for the largest expected instance and reuse it for
subsequent calls. Output `flow` and `price` arrays are supplied by the caller
and may also be reused. After workspace construction, the steady solve path
does not grow its internal vectors or perform container-driven heap
allocation. At the 50,000/200,000 benchmark size, `Stats::workspace_bytes`
corresponds to about 115.5 bytes per arc on macOS/arm64; the additional
`long double` balance arrays on LP64 Linux remain below the 128 bytes/arc
budget for this maximum size.

## Model and certificate convention

For node `v`, define generalized balance

```text
B(v) = sum(γ_e f_e for arcs entering v) - sum(f_e for arcs leaving v).
```

- `Mode::SinkConservation` enforces `B(v) = 0` for every `v != sink` and
  maximizes `B(sink)`.
- `Mode::SourceSink` enforces conservation at every node except `source`
  and `sink`.

The output prices use the standard generalized-flow labeling convention. For
a residual arc `r = (u -> v)` with residual gain `g_r`, its reduced gain is

```text
ρ(r) = g_r * price[u] / price[v].
```

The checker requires `ρ(r) <= 1 + tolerance` for every positive-capacity
residual arc. It independently recomputes sink inflow, conservation errors,
capacity violations, residual reduced-gain violations, and a price-derived
dual upper bound. For sink-only mode the bound is

```text
U = price[t] * Σ_e c_e * max(0, γ_e price[from] / price[to] - 1) / price[from].
```

For `Mode::SourceSink`, the omitted source conservation row is accounted for
by the source-balance correction in `verify_certificate`.

On the bundled benchmark, a quiet Release run reports median solve time around
0.21 s and minimum around 0.16 s on the validation arm64 host, with
conservation/capacity/reduced-gain errors near machine precision and dual
relative gap around `9e-16`. Shared-host scheduling can produce occasional
wall-time outliers; the median and repeated warm runs are the relevant steady
state measurements.

## Input validation

`solve` rejects non-finite capacities, negative capacities, non-finite or
non-positive gains, out-of-range endpoints/source/sink, and undersized output
spans. Zero-capacity arcs, parallel arcs, self-loops, disconnected components,
and networks with no sink-reachable path are handled as first-class cases.
