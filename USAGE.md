# Streaming Second-Order Statistics

`streaming_second_order.py` is a pure Python standard-library module for weighted
streaming mean, covariance, and Pearson correlation.  It keeps O(d²) state and
does not store observations.

## Basic usage

```python
from streaming_second_order import WeightedCovarianceAccumulator

stats = WeightedCovarianceAccumulator(dimension=4)

for row, weight in observations:
    stats.add(row, weight)

mean = stats.mean_vector()
covariance = stats.covariance_matrix()
correlation = stats.correlation_matrix()

print(correlation.zero_variance_columns)
```

`stats.mean` is a list-like vector and also supports `stats.mean()`.  The common
aliases `StreamingSecondOrderStats`, `StreamingCovariance`, and
`OnlineWeightedCovariance` refer to the same class.  A compatibility module is
also available as `streaming_covariance.py`, `streaming_stats.py`, and
`solution.py`.

## Blocks and tree merging

```python
shards = [
    WeightedCovarianceAccumulator.from_rows(d, block_rows, block_weights)
    for block_rows, block_weights in blocks
]

merged = WeightedCovarianceAccumulator.merge_all(shards)
covariance = merged.covariance_matrix()
```

`merge` combines the weighted means and centered cross-product summaries using
the exact two-accumulator decomposition:

```text
M = M_A + M_B + W_A W_B / (W_A + W_B) * (mean_B - mean_A)(mean_B - mean_A)^T
```

The same formula makes sequential, balanced-tree, and arbitrary shard merges
agree to floating-point roundoff.

## Weighted covariance convention

The default `correction="reliability"` estimator is unbiased for arbitrary
positive reliability weights:

```text
C = W / (W² - Σ wᵢ²) * Σ wᵢ (xᵢ - μ)(xᵢ - μ)^T
```

For unit weights this equals the usual denominator-`n-1` sample covariance.
Use `correction="population"` for the weighted second moment divided by `W`, or
`correction="frequency"` when weights are integer replicate counts and the
desired denominator is `W - ddof`.

The default reliability normalization matches `numpy.cov(..., aweights=weights)`
with the default `ddof=1` convention.

## Constant columns

A column with zero centered variance is reported in
`correlation.zero_variance_columns`.  By default, its correlation row and
column use safe numeric placeholders (`0.0` off the diagonal and `1.0` on the
diagonal).  Use `correlation_matrix(constant_fill=None)` to receive `None` for
undefined Pearson entries.

## Validation and durability

- Non-finite values, non-positive weights, and dimension mismatches raise
  `InvalidObservationError` or `DimensionMismatchError`.
- `update` snapshots O(d²) state and rolls the whole batch back if any row or
  weight is invalid.
- `to_dict`, `to_json`, `from_dict`, and `from_json` support moving shard
  summaries between processes.

## Tests and benchmark

```bash
python -m unittest -v test_streaming_second_order
python benchmark_streaming.py --dimension 32 --samples 1000000
```
