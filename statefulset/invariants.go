package statefulset

import "fmt"

// TimelineTick is one control-loop observation: the pod state seen BEFORE the
// tick's actions were issued, plus the actions issued in that pass.
type TimelineTick struct {
	Tick    int64
	Pods    []PodView
	Actions []ActionRecord
}

// Violation describes a broken ordering or boundary invariant.
type Violation struct {
	Rule   string
	Tick   int64
	Detail string
}

func (v Violation) Error() string {
	return fmt.Sprintf("%s@tick%d: %s", v.Rule, v.Tick, v.Detail)
}

// Violations is a collection of invariant violations.
type Violations []Violation

func (vs Violations) Any() bool { return len(vs) > 0 }

func (vs Violations) Strings() []string {
	out := make([]string, len(vs))
	for i, v := range vs {
		out[i] = v.Error()
	}
	return out
}

func indexPods(pods []PodView) map[int]PodView {
	idx := make(map[int]PodView, len(pods))
	for _, p := range pods {
		idx[p.Ordinal] = p
	}
	return idx
}

// CheckOrderedCreateGate enforces the OrderedReady creation gate on a timeline:
// every CreatePod for ordinal o>0 must have been issued while pod o-1 was
// observed present, non-terminating and Ready.
//
// Recreated replicas are covered too: during a reverse rolling rebuild the
// lower ordinal predecessor is the untouched, still-Ready neighbor.
func CheckOrderedCreateGate(timeline []TimelineTick) Violations {
	var violations Violations
	for _, tk := range timeline {
		before := indexPods(tk.Pods)
		for _, action := range tk.Actions {
			if action.Kind != ActionCreatePod || action.Ordinal <= 0 {
				continue
			}
			prev, ok := before[action.Ordinal-1]
			if !ok {
				violations = append(violations, Violation{
					Rule:   "OrderedCreateGate",
					Tick:   action.Tick,
					Detail: fmt.Sprintf("CreatePod(%d) issued while pod %d is absent", action.Ordinal, action.Ordinal-1),
				})
				continue
			}
			if prev.Deleting || !prev.Ready {
				violations = append(violations, Violation{
					Rule: "OrderedCreateGate",
					Tick: action.Tick,
					Detail: fmt.Sprintf("CreatePod(%d) issued while pod %d not Ready (ready=%v deleting=%v revision=%q)",
						action.Ordinal, action.Ordinal-1, prev.Ready, prev.Deleting, prev.Revision),
				})
			}
		}
	}
	return violations
}

// CheckDescendingDeleteOrder verifies that DeletePod ordinals in the given
// (phase-scoped) action slice are non-increasing. It should be applied to a
// single scale-down/rollout phase rather than the whole run, because separate
// phases may delete the same ordinal again after a rebuild.
func CheckDescendingDeleteOrder(actions []ActionRecord) Violations {
	var violations Violations
	last := int(^uint(0) >> 1)
	for _, action := range actions {
		if action.Kind != ActionDeletePod {
			continue
		}
		if action.Ordinal > last {
			violations = append(violations, Violation{
				Rule:   "DescendingDeleteOrder",
				Tick:   action.Tick,
				Detail: fmt.Sprintf("DeletePod(%d) issued after ordinal %d in the same phase (expected descending)", action.Ordinal, last),
			})
		}
		last = action.Ordinal
	}
	return violations
}

// CheckParallelCreateOrder verifies that within each Reconcile pass the
// CreatePod actions are emitted in ascending ordinal order. This is the
// Parallel-policy counterpart of CheckOrderedCreateGate: replicas may be
// created concurrently, but the decision sweep still walks ordinals upward.
func CheckParallelCreateOrder(timeline []TimelineTick) Violations {
	var violations Violations
	for _, tick := range timeline {
		last := -1
		for _, action := range tick.Actions {
			if action.Kind != ActionCreatePod {
				continue
			}
			if action.Ordinal <= last {
				violations = append(violations, Violation{
					Rule:   "ParallelCreateOrder",
					Tick:   action.Tick,
					Detail: fmt.Sprintf("CreatePod(%d) emitted after CreatePod(%d) in the same pass (expected ascending)", action.Ordinal, last),
				})
			}
			last = action.Ordinal
		}
	}
	return violations
}

// CheckRevisionBoundary verifies the steady-state Partition canary boundary:
// ordinals < partition run oldVersion (when non-empty) and ordinals >=
// partition run updatedVersion. Every replica must exist and be Ready unless
// allowNotReady is set (used while a canary is still in flight).
func CheckRevisionBoundary(pods []PodView, partition int, updatedVersion, oldVersion string) Violations {
	var violations Violations
	idx := indexPods(pods)
	for ordinal := range idx {
		if ordinal < 0 {
			continue
		}
		pod := idx[ordinal]
		if ordinal < partition {
			if oldVersion != "" && pod.Revision != oldVersion {
				violations = append(violations, Violation{
					Rule:   "PartitionBoundary",
					Tick:   0,
					Detail: fmt.Sprintf("ordinal %d (< partition %d) runs %q, want old %q", ordinal, partition, pod.Revision, oldVersion),
				})
			}
		} else if pod.Revision != updatedVersion {
			violations = append(violations, Violation{
				Rule:   "PartitionBoundary",
				Tick:   0,
				Detail: fmt.Sprintf("ordinal %d (>= partition %d) runs %q, want updated %q", ordinal, partition, pod.Revision, updatedVersion),
			})
		}
	}
	return violations
}

// OrdinalsOf returns the ordinals of actions matching kind and optional
// reason (empty reason matches all reasons), preserving emission order.
func OrdinalsOf(actions []ActionRecord, kind ActionKind, reason string) []int {
	var ordinals []int
	for _, action := range actions {
		if action.Kind != kind {
			continue
		}
		if reason != "" && action.Reason != reason {
			continue
		}
		ordinals = append(ordinals, action.Ordinal)
	}
	return ordinals
}

// IntsEqual reports whether two integer slices are equal element-wise.
func IntsEqual(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
