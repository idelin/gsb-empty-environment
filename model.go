// Package taint implements Kubernetes taint and toleration matching together
// with a cancelable NoExecute eviction timer.
package taint

import "time"

// Effect is a Kubernetes taint effect.
type Effect string

const (
	// EffectNoSchedule prevents new Pods from being scheduled.
	EffectNoSchedule Effect = "NoSchedule"
	// EffectPreferNoSchedule discourages but does not prevent scheduling.
	EffectPreferNoSchedule Effect = "PreferNoSchedule"
	// EffectNoExecute evicts running Pods that do not tolerate the taint.
	EffectNoExecute Effect = "NoExecute"
)

// TolerationOperator is the key/value comparison used by a Toleration.
type TolerationOperator string

const (
	// TolerationOpEqual requires both key and value to match. An empty
	// operator is treated as TolerationOpEqual, matching Kubernetes.
	TolerationOpEqual TolerationOperator = "Equal"
	// TolerationOpExists requires only the key to match. An empty key matches
	// every key.
	TolerationOpExists TolerationOperator = "Exists"

	// OperatorEqual and OperatorExists are short aliases for the operators.
	OperatorEqual  = TolerationOpEqual
	OperatorExists = TolerationOpExists
)

// Taint is a condition attached to a node. TimeAdded is the start of a
// NoExecute grace period. A nil TimeAdded means the first observation time.
type Taint struct {
	Key       string     `json:"key"`
	Value     string     `json:"value,omitempty"`
	Effect    Effect     `json:"effect"`
	TimeAdded *time.Time `json:"timeAdded,omitempty"`
}

// Toleration allows a Pod to tolerate matching taints. An empty Effect
// matches every effect. TolerationSeconds nil means unlimited; zero or a
// negative value means no grace.
type Toleration struct {
	Key               string             `json:"key"`
	Operator          TolerationOperator `json:"operator"`
	Value             string             `json:"value,omitempty"`
	Effect            Effect             `json:"effect,omitempty"`
	TolerationSeconds *int64             `json:"tolerationSeconds,omitempty"`
}

// Tolerates reports whether one toleration matches one taint according to the
// Kubernetes matching rules.
func (toleration Toleration) Tolerates(taint Taint) bool {
	if toleration.Effect != "" && toleration.Effect != taint.Effect {
		return false
	}

	switch toleration.Operator {
	case TolerationOpEqual, "":
		return toleration.Key == taint.Key && toleration.Value == taint.Value
	case TolerationOpExists:
		return toleration.Key == "" || toleration.Key == taint.Key
	default:
		return false
	}
}

// ToleratesTaint is the function form of Toleration.Tolerates.
func ToleratesTaint(toleration Toleration, taint Taint) bool {
	return toleration.Tolerates(taint)
}

// ToleratesTaint is the method form of the package-level helper.
func (toleration Toleration) ToleratesTaint(taint Taint) bool {
	return toleration.Tolerates(taint)
}

// MatchesTaint is an alias for ToleratesTaint.
func MatchesTaint(toleration Toleration, taint Taint) bool {
	return toleration.Tolerates(taint)
}

// HasToleration reports whether any toleration matches the taint.
func HasToleration(tolerations []Toleration, taint Taint) bool {
	for _, toleration := range tolerations {
		if toleration.Tolerates(taint) {
			return true
		}
	}
	return false
}

func cloneTaint(taint Taint) Taint {
	if taint.TimeAdded != nil {
		added := *taint.TimeAdded
		taint.TimeAdded = &added
	}
	return taint
}

func cloneTaints(taints []Taint) []Taint {
	if taints == nil {
		return nil
	}
	cloned := make([]Taint, len(taints))
	for i, taint := range taints {
		cloned[i] = cloneTaint(taint)
	}
	return cloned
}

func cloneToleration(toleration Toleration) Toleration {
	if toleration.TolerationSeconds != nil {
		seconds := *toleration.TolerationSeconds
		toleration.TolerationSeconds = &seconds
	}
	return toleration
}

func cloneTolerations(tolerations []Toleration) []Toleration {
	if tolerations == nil {
		return nil
	}
	cloned := make([]Toleration, len(tolerations))
	for i, toleration := range tolerations {
		cloned[i] = cloneToleration(toleration)
	}
	return cloned
}
