// This file defines the exact integer resource model (CPU millicores and memory
// bytes), component-wise admission arithmetic, QoS class derivation and the
// memory-shrink safety margin predicate.
package resize

import (
	"fmt"
	"math"
)

// Resources is a component-wise CPU/memory quantity. CPU is expressed in
// milli-cores (1000m == 1 core) and memory in bytes. The integer
// representation keeps admission arithmetic exact and avoids floating point
// drift.
type Resources struct {
	CPUMillis   int64 `json:"cpuMillis"`
	MemoryBytes int64 `json:"memoryBytes"`
}

// CPU returns a CPU quantity from cores (e.g. CPU(250) means 250m).
func CPU(milliCores int64) Resources { return Resources{CPUMillis: milliCores} }

// Memory returns a memory quantity from bytes.
func Memory(bytes int64) Resources { return Resources{MemoryBytes: bytes} }

// MiB returns n mebibytes as a Memory quantity.
func MiB(n int64) Resources { return Resources{MemoryBytes: n * 1024 * 1024} }

// Millicpu is an alias for CPU for readability at call sites.
func Millicpu(m int64) Resources { return Resources{CPUMillis: m} }

// Zero reports whether both components are zero.
func (r Resources) Zero() bool { return r.CPUMillis == 0 && r.MemoryBytes == 0 }

// Valid reports whether every component is non-negative.
func (r Resources) Valid() bool { return r.CPUMillis >= 0 && r.MemoryBytes >= 0 }

// Add returns r+a component-wise.
func (r Resources) Add(a Resources) Resources {
	return Resources{CPUMillis: r.CPUMillis + a.CPUMillis, MemoryBytes: r.MemoryBytes + a.MemoryBytes}
}

// Sub returns r-a component-wise. Callers must ensure the result is
// non-negative; use PositiveDelta when only growth matters.
func (r Resources) Sub(a Resources) Resources {
	return Resources{CPUMillis: r.CPUMillis - a.CPUMillis, MemoryBytes: r.MemoryBytes - a.MemoryBytes}
}

// MaxComponent returns the component-wise maximum.
func MaxComponent(a, b Resources) Resources {
	return Resources{
		CPUMillis:   maxInt64(a.CPUMillis, b.CPUMillis),
		MemoryBytes: maxInt64(a.MemoryBytes, b.MemoryBytes),
	}
}

// Fits reports whether r is within limit on every component. A zero limit
// component is treated as "unbounded" (matching Kubernetes where an absent
// resource limit means no cap).
func (r Resources) Fits(limit Resources) bool {
	if limit.CPUMillis > 0 && r.CPUMillis > limit.CPUMillis {
		return false
	}
	if limit.MemoryBytes > 0 && r.MemoryBytes > limit.MemoryBytes {
		return false
	}
	return true
}

// FitsExact is like Fits but a zero limit is treated as a hard zero. Used for
// strict node capacity accounting where Capacity is always fully specified.
func (r Resources) FitsExact(capacity Resources) bool {
	return r.CPUMillis <= capacity.CPUMillis && r.MemoryBytes <= capacity.MemoryBytes
}

// PositiveDelta returns max(0, target-current) per component, i.e. the extra
// node capacity that must be admitted to move from current to target.
func PositiveDelta(target, current Resources) Resources {
	return Resources{
		CPUMillis:   maxInt64(0, target.CPUMillis-current.CPUMillis),
		MemoryBytes: maxInt64(0, target.MemoryBytes-current.MemoryBytes),
	}
}

// NegativeDelta returns max(0, current-target) per component.
func NegativeDelta(current, target Resources) Resources { return PositiveDelta(current, target) }

// Equal reports component-wise equality.
func (r Resources) Equal(other Resources) bool { return r == other }

// String renders a compact human readable quantity.
func (r Resources) String() string {
	return fmt.Sprintf("cpu=%dm mem=%s", r.CPUMillis, formatBytes(r.MemoryBytes))
}

func formatBytes(b int64) string {
	if b <= 0 {
		return "0"
	}
	units := []string{"B", "KiB", "MiB", "GiB", "TiB"}
	value := float64(b)
	unit := 0
	for value >= 1024 && unit < len(units)-1 {
		value /= 1024
		unit++
	}
	if unit == 0 {
		return fmt.Sprintf("%dB", b)
	}
	return fmt.Sprintf("%.2f%s", value, units[unit])
}

func maxInt64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}

// ResourceRequirements mirrors corev1.ResourceRequirements for the two
// resources coordinated by this package.
type ResourceRequirements struct {
	Requests Resources `json:"requests"`
	Limits   Resources `json:"limits"`
}

// Valid enforces non-negative quantities and the Kubernetes-style invariant
// that a request may not exceed a present limit.
func (r ResourceRequirements) Valid() error {
	if !r.Requests.Valid() || !r.Limits.Valid() {
		return fmt.Errorf("resource quantities must be non-negative: %+v", r)
	}
	if r.Limits.CPUMillis > 0 && r.Requests.CPUMillis > r.Limits.CPUMillis {
		return fmt.Errorf("cpu request %dm exceeds limit %dm", r.Requests.CPUMillis, r.Limits.CPUMillis)
	}
	if r.Limits.MemoryBytes > 0 && r.Requests.MemoryBytes > r.Limits.MemoryBytes {
		return fmt.Errorf("memory request %d bytes exceeds limit %d bytes", r.Requests.MemoryBytes, r.Limits.MemoryBytes)
	}
	return nil
}

// QoSClass is the pod quality-of-service class. At runtime a resize must never
// move a pod between classes.
type QoSClass string

const (
	// QoSGuaranteed means every container has equal, positive CPU and memory
	// requests and limits.
	QoSGuaranteed QoSClass = "Guaranteed"
	// QoSBurstable means at least one resource is requested/limited but the
	// Guaranteed conditions are not met.
	QoSBurstable QoSClass = "Burstable"
	// QoBestEffort means no CPU/memory requests or limits are configured.
	QoBestEffort QoSClass = "BestEffort"
)

// QoSOf derives the pod QoS class from the per-container requirements exactly
// as the Kubernetes QoS semantics do for CPU and memory (regular containers
// only; init containers are out of scope for this node coordinator).
func QoSOf(containers []ResourceRequirements) QoSClass {
	if len(containers) == 0 {
		return QoBestEffort
	}
	bestEffort := true
	guaranteed := true
	for _, req := range containers {
		rq, lm := req.Requests, req.Limits
		// BestEffort: nothing requested or limited for either resource.
		if !(rq.CPUMillis == 0 && rq.MemoryBytes == 0 && lm.CPUMillis == 0 && lm.MemoryBytes == 0) {
			bestEffort = false
		}
		// Guaranteed: both resources have positive, equal requests and limits.
		if !(rq.CPUMillis > 0 && lm.CPUMillis > 0 && rq.CPUMillis == lm.CPUMillis &&
			rq.MemoryBytes > 0 && lm.MemoryBytes > 0 && rq.MemoryBytes == lm.MemoryBytes) {
			guaranteed = false
		}
	}
	switch {
	case guaranteed:
		return QoSGuaranteed
	case bestEffort:
		return QoBestEffort
	default:
		return QoSBurstable
	}
}

// memorySafe reports whether currentUsage fits under limit with at least
// margin fraction of headroom relative to the new limit:
//
//	currentUsage <= limit * (1 - margin)
//
// margin is clamped to [0, 0.95]. A non-positive limit is treated as unlimited
// and therefore safe; the caller only invokes this for finite target limits.
func memorySafe(currentUsage, limit int64, margin float64) bool {
	if limit <= 0 {
		return true
	}
	return currentUsage <= safeMemoryUsage(limit, margin)
}

// safeMemoryUsage returns the maximum current usage allowed under a reduced
// limit for the given safety margin: floor(limit*(1-margin)), with margin
// clamped to [0, 0.95].
func safeMemoryUsage(limit int64, margin float64) int64 {
	if limit <= 0 {
		return 0
	}
	if margin < 0 {
		margin = 0
	}
	if margin > 0.95 {
		margin = 0.95
	}
	return int64(math.Floor(float64(limit) * (1 - margin)))
}
