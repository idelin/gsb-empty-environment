# Weighted One-Dimensional Optimal Segmentation

A self-contained C++17 module for partitioning ordered, non-decreasing
weighted samples into exactly `K` contiguous, non-empty segments. Every segment
representative is its lower weighted median, and the objective is the total
weighted absolute deviation:

```text
min over boundaries  sum_segments sum_i in segment w_i * |x_i - median(segment)|
```

The implementation is single-threaded, has no third-party dependencies, and is
suitable for embedding in a C++ host.

## Build and Test

```bash
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release -j
ctest --test-dir build-release --output-on-failure
```

The CTest suite contains 21,412 assertions, including exhaustive `O(KN^2)`
dynamic-programming comparisons on hundreds of small random and degenerate
cases. An AddressSanitizer/UBSan build of the tests is also clean.

## Command Line

Input is a whitespace/comma-separated text file with one `coordinate weight`
pair per line. Lines beginning with `#` and blank lines are ignored.

```bash
printf '0 1\n1 1\n2 100\n3 1\n4 1\n' > pairs.txt
./build-release/wsb_cli --input pairs.txt --k 2 --format json
./build-release/wsb_cli --input pairs.txt --k 2 --format text --output result.txt
cat pairs.txt | ./build-release/wsb_cli --input - --k 2
```

JSON output contains zero-based half-open `[begin, end)` indices, the weighted
median, each segment cost, the recomputed total cost, and elapsed time.

## C++ API

```cpp
#include "wsb/weighted_segmentation.hpp"

std::vector<double> x = {0.0, 1.0, 2.0, 3.0, 4.0};
std::vector<double> w = {1.0, 1.0, 100.0, 1.0, 1.0};

wsb::Options options;
options.engine = wsb::Engine::divide_conquer_rolling; // default

wsb::Result result = wsb::solve_weighted_segments(x, w, /*k=*/2, options);

for (const wsb::Segment& segment : result.segments) {
    // segment.begin / segment.end are zero-based half-open indices
    // segment.median is exactly one of the input coordinates
    // segment.cost is the compensated direct weighted L1 cost
}
```

The pointer-based overload is also available:

```cpp
wsb::Result result = wsb::solve_weighted_segments(
    x.data(), w.data(), x.size(), k);
```

`wsb::SegmentationError` (derived from `std::invalid_argument`) is thrown for
empty input, null pointers, `K == 0`, `K > N`, non-finite coordinates or
weights, negative weights, and decreasing coordinates.

## Algorithm

1. Validate and normalize the ordered input.
2. Build compensated prefix sums of weights and `w_i * x_i`.
3. For an interval `[l, r)`, find the first prefix position `q` satisfying
   `2 * P[q] >= P[l] + P[r]`; the weighted median is `x[q - 1]`.
4. Evaluate the segment cost from prefix sums with FMA-friendly expressions.
5. Use the Monge/totally-monotone structure of one-dimensional weighted L1
   interval costs in the DP:
   - `divide_conquer_rolling`: divide-and-conquer monotone minima, with a
     monotone weighted-median pointer while scanning candidate predecessors
     inside each node.
   - `smawk`: an explicit SMAWK engine for cross-checking and alternative
     workloads.
6. Store compact `uint32_t` parent pointers per DP layer and reconstruct the
   exact `K` boundaries.
7. Recompute every returned segment cost directly over its samples with
   compensated summation for the reported total.

For the target `N = 200000`, `K = 128`, the benchmark reports
`ru_maxrss = 117,637,120` bytes (about `112 MiB` / `118 MB`), including the
parent table and prefix arrays; the 240 MB memory target is satisfied with
margin.

## Benchmarks

The benchmark generates reproducible profiles (`random`, `ties`, `zeros`,
`extreme`, `clusters`), validates coverage/order/cost, and reports timing and
`getrusage` peak RSS:

```bash
./build-release/wsb_bench 200000 128 1 random 5 dcroll
./build-release/wsb_bench 200000 128 1 ties 1 dcroll
./build-release/wsb_bench 200000 128 1 extreme 1 dcroll
```

A conventional `O(KN^2)` reference is provided for comparison:

```bash
./build-release/wsb_reference 1000 128 1
./build-release/wsb_bench 1000 128 1 random 3 dcroll
```

On the development host, the `N=1000, K=128` reference takes about
`0.96-1.56` seconds while this module takes about `9-17` milliseconds; the
scripted comparison shows roughly a 100x wall-time improvement and both return
the same optimal cost to floating-point precision. The full
`scripts/benchmark.sh` script configures, builds, tests, and runs these cases.

The shared development host was under heavy external load (load average roughly
58-105) during the target-scale runs; the reproducible target command is
`./build-final/wsb_bench 200000 128 1 random 1 dcroll`. The implementation is
single-threaded and its measured RSS is stable across profiles.

## Degenerate Inputs

- Equal coordinates: every segment median is the common coordinate and the
  exact cost is zero.
- Zero weights: they remain valid ordered samples and boundaries; weighted
  median selection ignores zero mass.
- Extreme weight ratios: weighted prefix selection and direct final cost use
  the supplied double weights; the `extreme` profile makes one weight one
  million times the sum of all other weights and is covered by tests.
- `K >= distinct coordinates`: duplicate coordinate groups can be split into
  multiple non-empty sample segments, producing equal adjacent median values
  while preserving non-decreasing codebook order.
- `K = N`: every segment is a singleton and has zero cost.

## Files

- `include/wsb/weighted_segmentation.hpp`: public C++17 API.
- `src/weighted_segmentation.cpp`: validation, cost oracle, DP engines,
  reconstruction, and compensated reporting.
- `src/main.cpp`: `wsb_cli` command-line host.
- `bench/benchmark.cpp`: correctness-checked performance and memory benchmark.
- `bench/reference_naive.cpp`: conventional quadratic DP reference.
- `tests/test_weighted_segmentation.cpp`: exhaustive and degenerate tests.
- `scripts/benchmark.sh`: reproducible build/test/benchmark entry point.
