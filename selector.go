package affinity

// MatchesSelector reports whether labels satisfy sel. A nil selector matches
// every label set.
func MatchesSelector(sel *LabelSelector, labels map[string]string) bool {
	if sel == nil {
		return true
	}
	for key, want := range sel.MatchLabels {
		got, ok := labels[key]
		if !ok || got != want {
			return false
		}
	}
	for _, requirement := range sel.MatchExpressions {
		if !requirementMatches(requirement, labels) {
			return false
		}
	}
	return true
}

func requirementMatches(requirement LabelSelectorRequirement, labels map[string]string) bool {
	value, present := labels[requirement.Key]
	switch requirement.Operator {
	case LabelSelectorOpIn:
		return present && containsString(requirement.Values, value)
	case LabelSelectorOpNotIn:
		return !present || !containsString(requirement.Values, value)
	case LabelSelectorOpExists:
		return present
	case LabelSelectorOpDoesNotExist:
		return !present
	default:
		return false
	}
}

func containsString(values []string, target string) bool {
	for _, value := range values {
		if value == target {
			return true
		}
	}
	return false
}

// cloneSelector returns a deep copy of sel so that augmenting a term's
// selector never mutates the caller's data.
func cloneSelector(sel *LabelSelector) *LabelSelector {
	if sel == nil {
		return nil
	}
	clone := &LabelSelector{
		MatchLabels:      make(map[string]string, len(sel.MatchLabels)),
		MatchExpressions: make([]LabelSelectorRequirement, len(sel.MatchExpressions)),
	}
	for key, value := range sel.MatchLabels {
		clone.MatchLabels[key] = value
	}
	for i, requirement := range sel.MatchExpressions {
		clone.MatchExpressions[i] = LabelSelectorRequirement{
			Key:      requirement.Key,
			Operator: requirement.Operator,
			Values:   append([]string(nil), requirement.Values...),
		}
	}
	return clone
}

// EffectiveSelector builds the selector used to evaluate a term against peer
// pods. It starts from the term's LabelSelector and merges the rolling-update
// isolation keys, looking up their values on owner (the pod that declares
// the rule):
//
//   - MatchLabelKeys add "key In (<owner value>)": only peers carrying the
//     same version label value are considered.
//   - MismatchLabelKeys add "key NotIn (<owner value>)": only peers carrying a
//     different version label value are considered.
//
// A missing owner label resolves to the empty string, matching the lookup
// behavior of the upstream scheduler.
func EffectiveSelector(term PodAffinityTerm, owner *Pod) *LabelSelector {
	selector := cloneSelector(term.LabelSelector)
	if owner == nil || (len(term.MatchLabelKeys) == 0 && len(term.MismatchLabelKeys) == 0) {
		return selector
	}
	if selector == nil {
		selector = &LabelSelector{}
	}
	for _, key := range term.MatchLabelKeys {
		selector.MatchExpressions = append(selector.MatchExpressions, LabelSelectorRequirement{
			Key:      key,
			Operator: LabelSelectorOpIn,
			Values:   []string{owner.Labels[key]},
		})
	}
	for _, key := range term.MismatchLabelKeys {
		selector.MatchExpressions = append(selector.MatchExpressions, LabelSelectorRequirement{
			Key:      key,
			Operator: LabelSelectorOpNotIn,
			Values:   []string{owner.Labels[key]},
		})
	}
	return selector
}
