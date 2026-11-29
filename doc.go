// Package promql provides the core evaluation semantics of Prometheus PromQL
// without external dependencies.
//
// It is deliberately storage-agnostic: callers supply a Matrix of time series
// and the package evaluates selectors, range functions, grouping aggregations,
// and vector-to-vector binary operations. Timestamps are Unix milliseconds,
// matching Prometheus' internal representation.
//
// The implementation preserves the details that commonly break simplified
// monitoring engines:
//
//   - staleness markers are recognized by their exact IEEE-754 bit pattern and
//     block instant-vector lookback;
//   - range vectors are left-open, right-closed and remove stale points;
//   - rate/increase perform counter reset correction and Prometheus-exact
//     boundary extrapolation, including zero-point truncation;
//   - aggregations distinguish by/without grouping and retain topk labels;
//   - binary vector operations enforce one-to-one or explicit group matching.
package promql
