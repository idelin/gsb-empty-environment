# GSB 1D/2D Convolution and Autocorrelation

A C++17 embeddable module for high-precision double-precision linear convolution,
correlation, and autocorrelation. It provides full, same-size, valid, and arbitrary
non-centered anchor output modes for 1D and 2D real fields.

The implementation uses Apple Accelerate double-precision DFT/FFT on macOS. Small and
medium workloads use the direct definition with the same accumulation order as the
reference; large workloads use padded real/complex DFT paths and cached kernel spectra.
No external FFT library is required.

## Build and test

```sh
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release
cmake --build build-cmake --parallel 4
ctest --test-dir build-cmake --output-on-failure
```

The test executable compares every supported mode and anchor against an independent
double-precision direct convolution reference. It also checks commutativity,
autocorrelation symmetry/zero-lag energy, singleton kernels, kernels larger than the
signal, empty valid output, NaN/infinity rejection, zero lengths, and invalid anchors.

## Coordinate convention

For 1D mathematical convolution:

```text
C[q] = sum_j K[j] * X[q-j]
```

The full result has `N + M - 1` samples.

- `ConvMode::Full`: returns all `N + M - 1` values.
- `ConvMode::Same`: returns `N` values as `Y[i] = C[i + anchor]`.
- `ConvMode::Valid`: returns `max(N - M + 1, 0)` values as
  `Y[i] = C[i + M - 1]`.

The default center anchor is `(M - 1) / 2`. Set `OutputSpec::center_anchor = false`
and `OutputSpec::anchor_row` to any kernel coordinate in `[0, M-1]`.

For 2D, the same convention applies independently to rows and columns. The default
center anchor is `(kernel_rows - 1) / 2, (kernel_cols - 1) / 2`.

Correlation is implemented by rotating the kernel by 180 degrees and transforming the
anchor coordinate. Autocorrelation is correlation of a signal/field with itself.

## Basic API

```cpp
#include <gsb/convolution.hpp>

gsb::Options options;
options.mode = gsb::ConvMode::Same;
options.center_anchor = false;
options.anchor_row = 3;

std::vector<double> y = gsb::convolve1d(
    signal.data(), signal.size(), kernel.data(), kernel.size(), options);

std::vector<double> c = gsb::correlate2d(
    field.data(), H, W, template_kernel.data(), KH, KW);

std::vector<double> a = gsb::autocorrelate1d(signal.data(), signal.size());
```

For repeated batches with the same kernel, construct a plan once and reuse its cached
frequency-domain kernel:

```cpp
gsb::ConvolutionPlan1D plan(kernel.data(), kernel.size(), signal_length);
std::vector<double> output(signal_length);
plan.apply(signal.data(), signal_length, output.data(), spec);

gsb::ConvolutionPlan2D plan2(kernel2d.data(), KH, KW, H, W);
plan2.apply(field.data(), H, W, output2d.data(), spec2d);
```

All invalid inputs throw `gsb::ConvolutionError`. The module rejects zero-length
signals/kernels, null pointers for non-empty ranges, non-finite values, and anchors
outside the kernel. `Valid` mode returns an empty result when the kernel is larger
than the field in either dimension.

## Benchmark

The benchmark reproduces the large batch shape from the task:

- 16 one-dimensional signals of length `999983` with a `131071`-point kernel.
- Four `2048 x 2048` fields with a `257 x 257` correlation kernel.

Run the phases separately so caller-owned arrays from the two phases do not coexist:

```sh
./build-cmake/gsb_bench --phase 1d --threads 2 --repeats 5 --mode same
./build-cmake/gsb_bench --phase 2d --threads 2 --repeats 5 --mode same
```

On the development Apple M1 Pro machine, the best-of-five two-worker batch results
were approximately `248.7 ms` for the 1D phase and `217.1 ms` for the 2D phase
(`465.8 ms` combined). Reported process peak RSS was about `216 MB` for the 1D phase
and `372 MB` for the 2D phase. The benchmark also supports `--threads 1`,
`--mode full|same|valid`, and custom dimensions.

The FFT path selects supported Accelerate lengths, including power-of-two and
`3/5/15 * 2^n` lengths, so prime input/kernel lengths such as `131071` and `524287`
are padded to efficient transforms instead of using a prime-size direct DFT.
