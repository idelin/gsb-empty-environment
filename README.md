# Group-wise INT4 Quantization Reference Library

Embeddable, standard-library-only C++17 implementation of AWQ/GPTQ-style
group-wise INT4 weight quantization for linear layers, including dense
`uint32_t` nibble packing, byte-order-independent serialization, FP32 vs
quantized MAC references, and analytical per-group error-bound verification.

## Layout

- `include/int4_group_quant.hpp` — single-header library (no dependencies
  beyond the C++17 standard library).
- `tests/test_int4_group_quant.cpp` — deterministic reference test suite
  (no test framework required).
- `CMakeLists.txt` — builds the test binary with the strict warning set.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

Or directly with the required warning flags:

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -pedantic -O2 \
    -Iinclude tests/test_int4_group_quant.cpp -o test_int4
./test_int4
```

## Quantization model

Weights are row-major matrices `W[M, K]`; quantization runs independently per
row along the input (K) dimension in contiguous groups of `group_size`.

- Asymmetric (unsigned codes):
  `scale = (max - min) / 15`,
  `zero_point = clamp(round(-min / scale), 0, 15)`,
  `q = clamp(round(x / scale) + zero_point, 0, 15)`.
- Symmetric (signed INT4 with `+8` bias):
  `scale = max(|min|, |max|) / 7`, `zero_point = 8`,
  so value `0` maps to code `8`, `+7*scale` to `15`, `-7*scale` to `1`.
- Dequantization is shared by both modes:
  `x_hat = scale * (q - zero_point)`.
- Scale selection: `ScaleMode::MinMax` or `ScaleMode::Mse`. The MSE mode
  grid-searches scale multipliers in `[mse_min_ratio, 1]`, recomputing the
  integer zero point for every asymmetric candidate and minimizing the
  group's total squared reconstruction error.
- Constant groups (range `<= eps`, including all-zero groups) never divide by
  zero: they are marked `scale = 0` and dequantize to exactly zero.

## Packing and padding

Eight 4-bit codes are packed into one `uint32_t` using an explicit,
documented interleaved low/high nibble layout. Logical nibble index
`j in 0..7` is stored at physical slot `slot(j) = [0, 4, 2, 6, 1, 5, 3, 7][j]`,
where slots count nibbles from the LSB. Packing and unpacking use the same
shift/mask logic, so the in-memory word is independent of host endianness.

When `K` is not a multiple of `group_size` or `8`:

- `padded_k` rounds K up to the least common multiple of `group_size` and 8.
- Trailing groups are evaluated at full `group_size` length with zero-padded
  entries included in the min/max statistics, so a short trailing group keeps
  a correctly sized scale instead of saturating every real weight.
- Padding nibbles are forced to code `0`; dequantization and both linear
  references mask them out, so they can never contribute to a MAC.

`serialize_packed` / `deserialize_packed` emit and consume an explicit
little-endian byte blob (magic header, shape fields, packed words, then
`scale`/`zero_point` per group). Corrupted, truncated or trailing-byte blobs
are rejected with exceptions.

## Error-bound verification

`verify_linear` recomputes the pure FP32 linear and the quantized linear and
checks every group against tight analytical bounds:

- Reconstruction: for `scale > 0` the bound is the maximum distance from any
  weight to its nearest (clipped) integer-grid value, which reduces to
  `scale / 2` for non-saturated weights and correctly covers saturated codes;
  constant groups use `max |w|` (zero for all-zero groups).
- MAC: `|sum_g (w_hat - w) x| <= sum_g bound_g * |x_g|`, evaluated per group
  and for the full output, with a small floating-point accumulation slack.

## Test coverage

The suite checks: exact interleaved bit layout and its inverse (including
all-`0xF` words and >15 masking), endian-independent serialization round trip
plus malformed-blob rejection, all-zero and constant groups (`scale = 0`,
exact zero outputs), extreme overflow clamping to codes `0`/`15`, unaligned
K with zero-padding masks, the symmetric `+8` signed bias, asymmetric zero
points in `[0, 15]`, MSE never losing to min-max, full per-group MAC bounds
across shapes/symmetries/modes, argument validation, and a 120-iteration
randomized fuzz over arbitrary shapes and group sizes.
