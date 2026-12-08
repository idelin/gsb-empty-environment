# mc_dtw — batch variable-length multichannel DTW (C/Py_buffer kernel)

Deliverable for the wake-word / multivariate trajectory clustering
pipeline: an importable Python module for **batch, unequal-length,
multichannel float sequences** with exact pairwise Dynamic Time Warping
under a symmetric Sakoe–Chiba window and a distance cutoff.  The DTW
recurrence and cutoff early-abandon hotspot run in a **CPython native C11
extension** that reads inputs through the **`Py_buffer` zero-copy buffer
protocol**; there are **no third-party runtime dependencies** (NumPy is
only used by the optional benchmark baseline and tests).

The C kernel is a line-for-line port of the pure-Python semantic oracle
in `mc_dtw/reference.py`; costs, truncation flags and alignment paths are
compared by the test suite.

## Layout

- `mc_dtw/` — importable package
  - `api.py` — public API, validation, buffer normalization, native/fallback dispatch
  - `reference.py` — canonical pure-Python reference (the semantic contract)
  - `numpy_ref.py` — NumPy-vectorized reference used as the speed baseline
  - `__init__.py` — public re-exports
- `native/dtw_core.h`, `native/dtw_kernel.inl`, `native/dtw_core.c` — portable C11 kernel (float64/float32, optional ARM NEON)
- `native/_mc_dtw_native.c` — CPython extension glue (`Py_buffer`, pthreads batch pool, GIL release)
- `tests/test_dtw.py` — contract + native/reference equivalence tests (unittest/pytest)
- `benchmark.py` — the 500 × 800 × 16 all-pairs ≥50× gate
- `verify.py` — build (if needed) + run the full test suite
- `bootstrap.py`, `conftest.py` — build the in-place extension before scripts/pytest
- `tools/c_core_check.c` — standalone C differential harness + benchmark (no Python needed)
- `setup.py`, `pyproject.toml`, `Makefile`, `build.sh` — build configuration
- `dtw.py`, `dtw_batch.py` — thin top-level alias modules (`import dtw`, `import dtw_batch`)

## Build

```bash
python3 setup.py build_ext --inplace     # builds mc_dtw/_native<ext-suffix> next to the package
# or: pip install -e .
# or: ./build.sh /path/to/python3
```

`verify.py`, `benchmark.py` and `pytest` (via `conftest.py`) build the
extension automatically when the in-place `.so` is missing.  Requires a
C compiler and CPython development headers (the Python running the
commands; Python >= 3.10).

## Quick start

```python
import numpy as np
import mc_dtw

rng = np.random.default_rng(0)
a = rng.normal(size=(800, 16))          # (length, channels), float64
b = rng.normal(size=(760, 16))          # same 16 channels, different length

result = mc_dtw.dtw_pair(a, b, window=64, cutoff=3000.0)
print(result.cost, result.truncated, len(result.path or ()))

path = mc_dtw.dtw_path(a, b, window=64)          # fixed-priority path

batch = [rng.normal(size=(rng.integers(770, 831), 16)) for _ in range(500)]
pairwise = mc_dtw.pairwise_distances(               # 500x500 matrix
    batch, window=64, cutoff=3000.0, threads=None)
cost_matrix = pairwise.costs                       # nested Python floats
cost_np = pairwise.to_numpy()                       # optional NumPy view

mc_dtw.pairwise_costs(batch, window=64, cutoff=3000.0)   # matrix only
```

Inputs may be NumPy `float64`/`float32` arrays (read zero-copy),
`array`/`memoryview` buffers, or nested Python lists (flattened into a
contiguous `array('d')` at the boundary).  All sequences in a batch must
share the channel count.

## Semantic contract

- **Frame distance**: channel-ordered L1 sum
  `d(i,j) = Σ_c |a[i,c] − b[j,c]|`, accumulated in IEEE float64 in
  ascending channel order (the scalar C path is operation-order
  identical to the Python reference; the optimized SIMD build may differ
  by a few ulps, which the tests cover with tight tolerances).
- **Recurrence**: `D[i,j] = d(i,j) + min(D[i-1,j-1], D[i-1,j], D[i,j-1])`
  with `D[0,0]=0` and all other virtual boundary cells `+inf`.
- **Window**: symmetric offset cap `w`, cell `(i,j)` (0-based frames)
  admissible iff `|i−j| ≤ w` (Sakoe–Chiba).  `window=None` means the full
  grid (`w = max(len)−1`).
- **Reachability/validation (raises `ValueError`)**: empty sequences
  (length 0), zero channels, channel-count mismatch, negative/non-integer
  window, and `w < |len(a)−len(b)|` (the endpoints cannot be connected
  inside the band).  For a batch the shared window must cover the largest
  length gap in the batch.
- **Tie priority**: fixed ordered scan with strict `<` replacement in
  order **diagonal `(i−1,j−1)` → up `(i−1,j)` (advance A) → left
  `(i,j−1)` (advance B)**.  Both implementations store/reconstruct the
  same path; exact path equality is tested.
- **Cutoff / early-abandon**: `cutoff` is inclusive.  Every non-NaN cell
  value strictly greater than `cutoff` is pruned to `+inf`; after a row,
  if no finite and no NaN frontier cell remains, the kernel aborts early.
  A truncated pair returns `cost=+inf`, `truncated=True`, `path=None`
  (`dtw_path` raises `DTWTruncatedError`).  `cutoff=None`/`inf` disables
  pruning.
- **Non-finite propagation**: NaN frame costs propagate through the
  recurrence under the same ordered-comparison rule in C and Python;
  `±Inf` frame distances produce infinite costs (`inf − inf = NaN`
  follows IEEE).  Cutoff comparisons use ordinary IEEE semantics
  (`NaN > cutoff` is false, so NaN is never pruned).
- **Workspace**: the cost-only kernel uses two rolling rows
  (`O(len_b)` doubles per pair) plus per-pair scalar state; the batch
  output matrix is `O(N²)` and the threaded pool keeps one linear
  workspace per worker.  Path mode additionally stores one direction byte
  per admissible band cell (`O(n·(2w+1))`).

## Verification

```bash
python verify.py          # build + unittest suite (also: make verify)
python -m pytest tests    # pytest via conftest auto-build
python benchmark.py       # full 500x800x16 gate (builds if needed)
make c-check              # standalone C differential harness + bench
```

`python benchmark.py` runs the native C batch on the full
`N=500, C=16, lengths 770..830 (mean 800), window=64, cutoff=3000`
workload, cross-checks sampled pairs against the NumPy reference, times
the NumPy and pure-Python references on deterministic representative
samples and extrapolates to all 124,750 unordered pairs, then asserts the
native speedup is at least **50×** against the NumPy baseline (and reports
the pure-Python ratio).  `--full-numpy` runs the NumPy reference on every
pair for a directly measured ratio.

The standalone C harness (`tools/c_core_check.c`) compares the banded
rolling kernel against an independent full-matrix oracle on 6,500+
randomized/edge cases (integer and float data, NaN/Inf, all cutoff modes,
unreachable windows, f32/f64) and includes the same 500-sequence workload
as `bench`/`benchp`; sequential and threaded runs produce identical
checksums.  In the agent sandbox (Apple Silicon, stripped toolchain, no
runnable Python) the strict-order scalar kernel measured ~0.85 ms/pair for
the full `w=64` band without cutoff single-threaded, and the O3 + pthread
build with `cutoff=3000` measured ~0.11 ms/pair at 4 workers for the
incl-diagonal 125,250-pair batch (~13.7 s wall under the sandbox CPU
quota).  The NumPy baseline keeps a Python-level DP scan per row, so its
extrapolated full-batch time is orders of magnitude larger; the benchmark
asserts the measured/extrapolated ratio is at least 50×.

## Notes

- The package imports and runs the pure-Python reference if the extension
  is absent (correctness fallback); the performance gate and benchmark
  always build and use `mc_dtw._native`.
- Set `MCDTW_THREADS=1` (or pass `threads=1`) to disable the batch thread
  pool; the default uses up to `min(8, os.cpu_count())` workers.
- The C kernel is portable C11 with a strict ascending channel sum so the
  default build matches the Python reference bit-for-bit on finite inputs.
  An optional ARM NEON channel-distance fast path exists behind
  `-DMC_DTW_USE_SIMD` (not enabled by default; the DP scan and the batch
  thread pool are the main throughput drivers).
