package autoscaler

import (
	"fmt"
	"strconv"
	"strings"
)

// tolerationMatchesTaint implements Kubernetes-style toleration matching.
func tolerationMatchesTaint(tol Toleration, taint Taint) bool {
	if tol.Effect != "" && tol.Effect != taint.Effect {
		return false
	}
	op := strings.ToLower(strings.TrimSpace(tol.Operator))
	if op == "" {
		op = "equal"
	}
	// An empty key with Exists matches all taints, as in Kubernetes.
	if tol.Key == "" {
		return op == "exists" || op == "equal"
	}
	if tol.Key != taint.Key {
		return false
	}
	if op == "exists" {
		return true
	}
	return tol.Value == taint.Value
}

func taintsTolerated(taints []Taint, tolerations []Toleration) (ok bool, hadPreference bool) {
	for _, taint := range taints {
		if taint.Effect == TaintPreferNoSchedule {
			if !tolerationMatchesTaintAny(taint, tolerations) {
				hadPreference = true
			}
			continue
		}
		if taint.Effect != TaintNoSchedule && taint.Effect != TaintNoExecute {
			continue
		}
		if !tolerationMatchesTaintAny(taint, tolerations) {
			return false, hadPreference
		}
	}
	return true, hadPreference
}

func tolerationMatchesTaintAny(taint Taint, tolerations []Toleration) bool {
	for _, tol := range tolerations {
		if tolerationMatchesTaint(tol, taint) {
			return true
		}
	}
	return false
}

func matchLabelSelector(selector LabelSelector, labels map[string]string) bool {
	for key, want := range selector.MatchLabels {
		if labels[key] != want {
			return false
		}
	}
	for _, expr := range selector.MatchExpressions {
		if !matchRequirement(expr, labels) {
			return false
		}
	}
	return true
}

func matchRequirement(expr NodeSelectorRequirement, labels map[string]string) bool {
	value, exists := labels[expr.Key]
	switch strings.ToLower(strings.TrimSpace(expr.Operator)) {
	case "in":
		if !exists {
			return false
		}
		for _, candidate := range expr.Values {
			if value == candidate {
				return true
			}
		}
		return false
	case "notin":
		if !exists {
			return true
		}
		for _, candidate := range expr.Values {
			if value == candidate {
				return false
			}
		}
		return true
	case "exists":
		return exists
	case "doesnotexist":
		return !exists
	case "gt", "lt":
		if !exists || len(expr.Values) == 0 {
			return false
		}
		actual, err1 := strconv.ParseInt(value, 10, 64)
		bound, err2 := strconv.ParseInt(expr.Values[0], 10, 64)
		if err1 != nil || err2 != nil {
			return false
		}
		if strings.ToLower(expr.Operator) == "gt" {
			return actual > bound
		}
		return actual < bound
	default:
		return false
	}
}

func matchNodeSelector(node map[string]string, selector map[string]string) bool {
	for key, want := range selector {
		if node[key] != want {
			return false
		}
	}
	return true
}

// matchNodeAffinity evaluates required node affinity and volume node affinity.
func matchNodeAffinity(affinity *NodeAffinity, labels map[string]string) bool {
	if affinity == nil {
		return true
	}
	// Kubernetes ORs selector terms; an empty list imposes no constraint.
	if len(affinity.Required) == 0 {
		return true
	}
	for _, term := range affinity.Required {
		matches := true
		for _, expr := range term.MatchExpressions {
			if !matchRequirement(expr, labels) {
				matches = false
				break
			}
		}
		if matches {
			return true
		}
	}
	return false
}

func podAffinityTerms(p Pod) []PodAffinityTerm {
	out := append([]PodAffinityTerm(nil), p.PodAffinity...)
	if p.Affinity != nil {
		out = append(out, p.Affinity.PodAffinity...)
	}
	return out
}

func podAntiAffinityTerms(p Pod) []PodAffinityTerm {
	out := append([]PodAffinityTerm(nil), p.PodAntiAffinity...)
	if p.Affinity != nil {
		out = append(out, p.Affinity.PodAntiAffinity...)
	}
	return out
}

func requiredNodeAffinity(p Pod) *NodeAffinity {
	if p.NodeAffinity != nil {
		return p.NodeAffinity
	}
	if p.Affinity != nil {
		return p.Affinity.NodeAffinity
	}
	return nil
}

func podToleratesNode(p Pod, taints []Taint) bool {
	ok, _ := taintsTolerated(taints, p.Tolerations)
	return ok
}

func podMatchesNodeBase(p Pod, n Node, taints []Taint) (bool, string) {
	if !nodeUsable(n) {
		return false, "node is not ready or is cordoned"
	}
	labels := n.Labels
	if !matchNodeSelector(labels, p.NodeSelector) {
		return false, "node selector does not match"
	}
	if !matchNodeAffinity(requiredNodeAffinity(p), labels) {
		return false, "required node affinity does not match"
	}
	if !matchNodeAffinity(p.VolumeNodeAffinity, labels) {
		return false, "volume node affinity does not match"
	}
	if len(p.VolumeZones) > 0 {
		zone := nodeZone(labels)
		found := false
		for _, allowed := range p.VolumeZones {
			if allowed == zone {
				found = true
				break
			}
		}
		if !found {
			return false, "volume zone does not match node zone"
		}
	}
	if !podToleratesNode(p, taints) {
		return false, "untolerated taint"
	}
	return true, ""
}

func nodeUsable(n Node) bool {
	if n.NotReady || n.Unschedulable || n.Cordoned {
		return false
	}
	// A zero-valued Ready field is common in snapshots. Treat it as ready
	// unless one of the explicit negative markers above is set.
	return true
}

func nodeZone(labels map[string]string) string {
	for _, key := range []string{
		"topology.kubernetes.io/zone",
		"failure-domain.beta.kubernetes.io/zone",
		"zone",
	} {
		if value := labels[key]; value != "" {
			return value
		}
	}
	return ""
}

func podMatchesSelectorForSpread(p Pod, selector LabelSelector) bool {
	return matchLabelSelector(selector, p.Labels)
}

func spreadWhenUnsatisfiable(value string) string {
	if value == "" {
		return "DoNotSchedule"
	}
	return value
}

func describePod(p Pod) string {
	if p.Namespace != "" {
		return fmt.Sprintf("%s/%s", p.Namespace, p.Name)
	}
	return p.Name
}
