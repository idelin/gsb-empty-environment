package pdb

import (
	"errors"
	"fmt"
)

// Sentinel errors returned during eviction adjudication. Callers may use
// errors.Is to distinguish budget rejections from object lookup failures.
var (
	// ErrPodNotFound means the target pod does not exist in the store.
	ErrPodNotFound = errors.New("pdb: pod not found")
	// ErrPodNotScheduled mirrors upstream: eviction of a pod not bound to a
	// node is rejected.
	ErrPodNotScheduled = errors.New("pdb: pod is not assigned to a node")
	// ErrMultiplePDBs is returned when a pod is selected by more than one PDB,
	// a configuration Kubernetes forbids.
	ErrMultiplePDBs = errors.New("pdb: pod matches more than one PodDisruptionBudget")
	// ErrBudgetExhausted means disruptionsAllowed (after in-flight deductions)
	// is zero and no unhealthy-pod exemption applies.
	ErrBudgetExhausted = errors.New("pdb: no disruption budget available")
	// ErrInvalidSpec is returned for PDB objects that cannot produce a valid
	// desiredHealthy value.
	ErrInvalidSpec = errors.New("pdb: invalid PodDisruptionBudget spec")
	// ErrConflict is returned when an optimistic ResourceVersion precondition
	// no longer matches the live pod.
	ErrConflict = errors.New("pdb: resource version conflict")
)

// normalizePolicy applies the API default unhealthyPodEvictionPolicy.
func normalizePolicy(policy UnhealthyPodEvictionPolicy) UnhealthyPodEvictionPolicy {
	if policy == "" {
		return IfHealthyBudget
	}
	return policy
}

// normalizeSpec fills in defaults: IfHealthyBudget for the unhealthy policy and,
// when neither minAvailable nor maxUnavailable is given, maxUnavailable=1%
// (the Kubernetes disruption controller default).
func normalizeSpec(spec *PodDisruptionBudgetSpec) *PodDisruptionBudgetSpec {
	normalized := *spec
	normalized.UnhealthyPolicy = normalizePolicy(spec.UnhealthyPolicy)
	if normalized.MinAvailable == nil && normalized.MaxUnavailable == nil {
		defaultOnePercent := FromString("1%")
		normalized.MaxUnavailable = &defaultOnePercent
	}
	return &normalized
}

// validateSpec validates structural fields and that an integer threshold is not
// larger than any possible expectedPods input. Percentage bounds ([0,100]) are
// checked while parsing the IntOrString.
func validateSpec(spec *PodDisruptionBudgetSpec) error {
	if spec == nil {
		return fmt.Errorf("%w: nil spec", ErrInvalidSpec)
	}
	if spec.MinAvailable != nil && spec.MaxUnavailable != nil {
		// Upstream admission forbids setting both fields; minAvailable would
		// win silently otherwise, so reject the ambiguous object explicitly.
		return fmt.Errorf("%w: minAvailable and maxUnavailable are mutually exclusive", ErrInvalidSpec)
	}
	if err := validateSelector(&spec.Selector); err != nil {
		return err
	}
	if spec.MinAvailable != nil {
		if _, _, isPercent, err := spec.MinAvailable.numeric(); err != nil {
			return err
		} else if !isPercent && int(spec.MinAvailable.IntVal) < 0 {
			return fmt.Errorf("%w: minAvailable must not be negative", ErrInvalidSpec)
		}
	}
	if spec.MaxUnavailable != nil {
		if _, _, isPercent, err := spec.MaxUnavailable.numeric(); err != nil {
			return err
		} else if !isPercent && spec.MaxUnavailable.IntVal < 0 {
			return fmt.Errorf("%w: maxUnavailable must not be negative", ErrInvalidSpec)
		}
	}
	switch spec.UnhealthyPolicy {
	case "", IfHealthyBudget, AlwaysAllow:
	default:
		return fmt.Errorf("%w: unknown unhealthyPodEvictionPolicy %q", ErrInvalidSpec, spec.UnhealthyPolicy)
	}
	return nil
}

// desiredHealthy computes the minimum number of pods that must remain healthy.
//
// minAvailable:
//
//	integer   N -> N
//	percent   P -> ceil(P/100 * expectedPods)
//
// maxUnavailable:
//
//	integer   N -> expectedPods - N
//	percent   P -> expectedPods - ceil(P/100 * expectedPods)
//
// Percentage rounding is always upward (ceil), exactly as in the upstream
// disruption controller. The result is clamped to [0, expectedPods].
func desiredHealthy(spec *PodDisruptionBudgetSpec, expectedPods int) (int, error) {
	if expectedPods < 0 {
		return 0, errNegativeExpected
	}
	normalized := normalizeSpec(spec)

	if normalized.MinAvailable != nil {
		intVal, pct, isPercent, err := normalized.MinAvailable.numeric()
		if err != nil {
			return 0, err
		}
		var desired int
		if isPercent {
			desired = ceilPercentage(pct, expectedPods)
		} else {
			desired = intVal
		}
		return clampDesired(desired, expectedPods), nil
	}

	// MaxUnavailable is guaranteed non-nil after normalization.
	intVal, pct, isPercent, err := normalized.MaxUnavailable.numeric()
	if err != nil {
		return 0, err
	}
	var unavailable int
	if isPercent {
		unavailable = ceilPercentage(pct, expectedPods)
	} else {
		unavailable = intVal
	}
	if unavailable > expectedPods {
		unavailable = expectedPods
	}
	return expectedPods - unavailable, nil
}

func clampDesired(desired, expectedPods int) int {
	if desired < 0 {
		return 0
	}
	if desired > expectedPods {
		return expectedPods
	}
	return desired
}
