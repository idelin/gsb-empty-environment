package resize

import (
	"fmt"
	"strings"
)

// basicRequestValidation checks request envelope and spec well-formedness
// without comparing against the registered pod.
func basicRequestValidation(req ResizeRequest) []FieldViolation {
	var violations []FieldViolation
	if req.PodKey == "" {
		violations = append(violations, FieldViolation{Field: "podKey", Old: "", New: ""})
	}
	if len(req.Proposed.Containers) == 0 {
		violations = append(violations, FieldViolation{Field: "proposed.containers", Old: "", New: "empty"})
	}
	seen := make(map[string]struct{}, len(req.Proposed.Containers))
	for i, c := range req.Proposed.Containers {
		if c.Name == "" {
			violations = append(violations, FieldViolation{
				Field: fmt.Sprintf("containers[%d].name", i), Old: "", New: "",
			})
		}
		if _, dup := seen[c.Name]; dup && c.Name != "" {
			violations = append(violations, FieldViolation{
				Field: fmt.Sprintf("containers[%d].name", i), Old: "unique", New: c.Name,
			})
		}
		seen[c.Name] = struct{}{}
		if !c.Policy.Valid() {
			violations = append(violations, FieldViolation{
				Field: fmt.Sprintf("containers[%s].resizePolicy", c.Name),
				Old:   string(PolicyNotRequired), New: string(c.Policy),
			})
		}
		if err := c.Resources.Valid(); err != nil {
			violations = append(violations, FieldViolation{
				Field: fmt.Sprintf("containers[%s].resources", c.Name),
				Old:   "", New: err.Error(),
			})
		}
	}
	return violations
}

// detectImmutableDrift compares the immutable identity/template fields of the
// registered running pod against the proposed spec. Only resources and
// resizePolicy are allowed to differ.
func detectImmutableDrift(current, proposed PodSpec) []FieldViolation {
	var violations []FieldViolation

	check := func(field, oldVal, newVal string) {
		if oldVal != newVal {
			violations = append(violations, FieldViolation{Field: field, Old: oldVal, New: newVal})
		}
	}
	check("podUID", current.PodUID, proposed.PodUID)
	check("namespace", current.Namespace, proposed.Namespace)
	check("name", current.Name, proposed.Name)
	check("nodeName", current.NodeName, proposed.NodeName)

	currentNames := make([]string, 0, len(current.Containers))
	proposedNames := make([]string, 0, len(proposed.Containers))
	currentByName := make(map[string]ContainerSpec, len(current.Containers))
	for _, c := range current.Containers {
		currentNames = append(currentNames, c.Name)
		currentByName[c.Name] = c
	}
	proposedByName := make(map[string]ContainerSpec, len(proposed.Containers))
	for _, c := range proposed.Containers {
		proposedNames = append(proposedNames, c.Name)
		proposedByName[c.Name] = c
	}

	// Container set must be identical (no add/remove; that requires a pod
	// recreation rather than an in-place resize).
	for _, name := range currentNames {
		pc, ok := proposedByName[name]
		if !ok {
			violations = append(violations, FieldViolation{
				Field: "containers[" + name + "].present", Old: "present", New: "missing",
			})
			continue
		}
		cur := currentByName[name]
		check("containers["+name+"].image", cur.Image, pc.Image)
	}
	for _, name := range proposedNames {
		if _, ok := currentByName[name]; !ok {
			violations = append(violations, FieldViolation{
				Field: "containers[" + name + "].present", Old: "missing", New: "present",
			})
		}
	}
	return violations
}

// plannedChange is one container's resolved before/after mutation.
type plannedChange struct {
	name         string
	runtimeKey   string
	policy       ResizePolicy
	old          ResourceRequirements
	new          ResourceRequirements
	memoryShrink bool
	memoryGrowth bool
}

// resizePlan is the fully resolved, node-admission-ready description of a pod
// resize attempt.
type resizePlan struct {
	changes            []plannedChange
	oldPodRequests     Resources
	newPodRequests     Resources
	projectedAllocated Resources
	qosFrom            QoSClass
	qosTo              QoSClass
	hasRestart         bool
	hasHot             bool
}

// buildPlan resolves the request against the committed pod view and performs
// the immutable/QoS gates plus arithmetic projection. The caller still owns
// node capacity and runtime safety checks.
func buildPlan(node *NodeState, pod *podState, req ResizeRequest) (*resizePlan, error) {
	if violations := basicRequestValidation(req); len(violations) > 0 {
		return nil, &ValidationError{Kind: ReasonInvalidSpec, Violations: violations, Cause: ErrInvalidRequest}
	}

	if drift := detectImmutableDrift(pod.spec, req.Proposed); len(drift) > 0 {
		kind := ReasonImmutableField
		cause := ErrImmutableField
		for _, v := range drift {
			if strings.Contains(v.Field, "].present") {
				kind = ReasonContainerSetDrift
				cause = ErrContainerSetDrift
				break
			}
		}
		return nil, &ValidationError{Kind: kind, Violations: drift, Cause: cause}
	}

	qosFrom := QoSOf(requirementSlice(pod.spec))
	qosTo := QoSOf(requirementSlice(req.Proposed))
	if qosFrom != qosTo {
		return nil, &QoSChangeError{From: qosFrom, To: qosTo}
	}

	plan := &resizePlan{qosFrom: qosFrom, qosTo: qosTo}
	plan.oldPodRequests = podRequestTotal(pod.spec)
	plan.newPodRequests = podRequestTotal(req.Proposed)
	plan.projectedAllocated = node.ProjectedAllocated(plan.oldPodRequests, plan.newPodRequests)

	for _, pc := range req.Proposed.Containers {
		cur, ok := pod.spec.Container(pc.Name)
		if !ok {
			return nil, &ValidationError{
				Kind: ReasonContainerSetDrift,
				Violations: []FieldViolation{{
					Field: "containers[" + pc.Name + "].present", Old: "present", New: "missing",
				}},
				Cause: ErrContainerSetDrift,
			}
		}
		policy := pc.Policy
		if policy == "" {
			policy = PolicyNotRequired
		}
		change := plannedChange{
			name:       pc.Name,
			runtimeKey: pc.RuntimeKey(),
			policy:     policy,
			old:        cur.Resources,
			new:        pc.Resources,
		}
		oldMemLim := cur.Resources.Limits.MemoryBytes
		newMemLim := pc.Resources.Limits.MemoryBytes
		change.memoryShrink = newMemLim < oldMemLim
		change.memoryGrowth = newMemLim > oldMemLim || (oldMemLim == 0 && newMemLim > 0)
		if policy == PolicyRestartContainer {
			plan.hasRestart = true
		} else {
			plan.hasHot = true
		}
		plan.changes = append(plan.changes, change)
	}

	// Keep spec order for deterministic execution and diagnostics. Hot steps
	// run first in this order; restart steps are grouped into a coordinated
	// batch afterwards.
	return plan, nil
}
