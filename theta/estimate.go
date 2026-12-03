package theta

import "math"

// Estimate returns the Theta cardinality estimate.
//
// In exact mode (theta == 1) the retained set is the complete distinct set,
// so the estimate is exactly the retained count m.  In sampling mode the
// sketch retains m hashes inside the threshold domain theta; the Horvitz-
// Thompson / KMV Theta estimator is
//
//	N_hat = m / theta.
//
// For a full single-stream sketch m = k and theta = U(H_(k)) is the k-th
// order statistic of the uniform hash coordinates, giving the canonical
// DataSketches estimate k/theta (the slight finite-k upward bias is 1/k,
// far below the standard error).
func (s *Sketch) Estimate() float64 {
	m := len(s.heap)
	if m == 0 {
		return 0
	}
	if s.theta >= 1.0 {
		return float64(m)
	}
	return float64(m) / s.theta
}

// UnbiasedEstimate returns the exactly unbiased simple-KMV estimator
//
//	N_hat_KMV = (m - 1) / theta
//
// where theta = U(H_(m)) is the normalized m-th smallest retained hash.  For a
// converged capacity-k sketch m = k this is the DataSketches KMV formula
// (k-1)/V(kth): because H_(k) ~ Beta(k, n-k+1), E[1/H_(k)] = n/(k-1), so
// E[(k-1)/theta] = n.  Degenerate states (empty, exact, or a single retained
// hash) fall back to Estimate.
func (s *Sketch) UnbiasedEstimate() float64 {
	m := len(s.heap)
	if m == 0 || s.theta >= 1.0 || m < 2 {
		return s.Estimate()
	}
	return float64(m-1) / s.theta
}

// NominalRSE returns the design relative standard error 1/sqrt(k-1) of a
// full capacity-k KMV/Theta sketch (DataSketches documents RSE ≈ 1/sqrt(k)
// and the simple KMV bound RSE ≤ 1/sqrt(k-2)).
func (s *Sketch) NominalRSE() float64 {
	if s.k <= 1 {
		return 1
	}
	return 1 / math.Sqrt(float64(s.k-1))
}

// RSE returns the state-dependent approximate relative standard error of
// Estimate:
//
//	RSE ≈ sqrt((1 - theta) / m).
//
// The expression follows from the delta method on the k-th order statistic
// (equivalently the binomial threshold-sampling variance of m ~ Bin(N, theta)).
// For a full sketch m = k and theta ≈ k/N it reduces to ≈ 1/sqrt(k), matching
// NominalRSE.  For selective Intersection/AnotB results with few retained
// hashes it widens automatically, so the confidence bounds stay honest.  It
// is zero in exact mode because the count is then known exactly.
func (s *Sketch) RSE() float64 {
	m := len(s.heap)
	if m == 0 || s.theta >= 1.0 {
		return 0
	}
	relativeVariance := (1 - s.theta) / float64(m)
	if relativeVariance < 0 {
		relativeVariance = 0
	}
	return math.Sqrt(relativeVariance)
}

// StdDev returns the approximate standard deviation of Estimate.
func (s *Sketch) StdDev() float64 {
	return s.Estimate() * s.RSE()
}

// LowerBound returns the lower confidence bound at numStdDev standard
// deviations: max(0, Estimate - numStdDev*StdDev).  numStdDev = 1 is roughly
// a 68% interval and 2 roughly a 95% interval under the Gaussian approximation
// that is accurate for large k.
func (s *Sketch) LowerBound(numStdDev float64) float64 {
	estimate := s.Estimate()
	if estimate <= 0 {
		return 0
	}
	lower := estimate - numStdDev*s.StdDev()
	if lower < 0 {
		return 0
	}
	return lower
}

// UpperBound returns the upper confidence bound at numStdDev standard
// deviations: Estimate + numStdDev*StdDev.
func (s *Sketch) UpperBound(numStdDev float64) float64 {
	return s.Estimate() + numStdDev*s.StdDev()
}

// ConfidenceInterval returns (LowerBound, UpperBound) at numStdDev.
func (s *Sketch) ConfidenceInterval(numStdDev float64) (lower, upper float64) {
	return s.LowerBound(numStdDev), s.UpperBound(numStdDev)
}

// Contains reports whether the true cardinality n lies within the
// numStdDev confidence interval.  It is intended for validation and tests.
func (s *Sketch) Contains(n float64, numStdDev float64) bool {
	return n >= s.LowerBound(numStdDev) && n <= s.UpperBound(numStdDev)
}
