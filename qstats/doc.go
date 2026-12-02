// Package qstats implements dependency-free statistics construction and
// cardinality estimation for a SQL query planner.
//
// # Statistics built from a sample stream
//
//   - Single-column MCV (most frequent values) with exact counts, via
//     ColumnBuilder / BuildColumn.
//   - Equi-depth histogram built over the values left after MCV and NULL
//     removal, with cross-bucket linear interpolation for ranges.
//   - Exact NULL ratio and a HyperLogLog NDV sketch (SplitMix-mixed FNV
//     hashes, p=4..18).
//   - Multi-column joint MCV combinations and a directed functional
//     dependency degree matrix, via JointBuilder / BuildJointStats.
//
// # Selectivity model
//
// Every estimate is clamped to [0,1]. A single-column condition combines
// exact MCV hit counts (MCV values are deducted from the histogram path),
// NULL ratio, and histogram estimates: ranges use linear interpolation of
// the bucket domain; non-MCV equality/IN points use the bucket's uniform
// distinct-value density.
//
// For a conjunction over columns that have joint statistics, the package
// computes the independence product p_ind, an exact joint-MCV matched mass
// p_joint plus a residual histogram-rate model p_joint_model, and blends
// them with an exponential dependency-decay weight
//
//	w_ind = exp(-lambda * d)
//	sel   = w_ind * p_ind + (1 - w_ind) * p_joint_model
//
// where d is the strongest directed functional dependency degree in [0,1]
// and lambda defaults to 3. The result is additionally bounded by the
// smallest conjunct marginal to preserve AND monotonicity. Disjunctions are
// evaluated by inclusion-exclusion over atom subsets, each routed through
// the correlation-aware conjunction engine.
//
// The package uses only the Go standard library.
package qstats
