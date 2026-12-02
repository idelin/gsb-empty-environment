package quota

import (
	"fmt"

	"prescreen.local/ps-ce14ee4f3d/resource"
)

// Matches reports whether the quota applies to the pod under its legacy
// scopes and scopeSelector. An unconstrained quota matches every pod.
func Matches(q ResourceQuota, pod *resource.Pod) (bool, error) {
	for _, scope := range q.Scopes {
		ok, err := matchLegacyScope(scope, pod)
		if err != nil {
			return false, err
		}
		if !ok {
			return false, nil
		}
	}
	if q.Selector != nil {
		for _, req := range q.Selector.MatchExpressions {
			ok, err := matchRequirement(req, pod)
			if err != nil {
				return false, err
			}
			if !ok {
				return false, nil
			}
		}
	}
	return true, nil
}

func matchLegacyScope(scope string, pod *resource.Pod) (bool, error) {
	switch scope {
	case ScopeTerminating:
		return resource.IsTerminating(pod), nil
	case ScopeNotTerminating:
		return !resource.IsTerminating(pod), nil
	case ScopeBestEffort:
		return resource.IsBestEffort(pod), nil
	case ScopeNotBestEffort:
		return !resource.IsBestEffort(pod), nil
	case ScopePriorityClass:
		return false, fmt.Errorf("%w: legacy %s scope requires a scopeSelector",
			ErrSelectorInvalid, ScopePriorityClass)
	default:
		return false, fmt.Errorf("%w: unknown scope %q", ErrSelectorInvalid, scope)
	}
}

func matchRequirement(req ScopeSelectorRequirement, pod *resource.Pod) (bool, error) {
	switch req.Operator {
	case OpExists:
		return scopePredicateTrue(req.ScopeName, pod)
	case OpDoesNotExist:
		ok, err := scopePredicateTrue(req.ScopeName, pod)
		return !ok, err
	case OpIn:
		if len(req.Values) == 0 {
			return false, fmt.Errorf("%w: %s requires values", ErrSelectorInvalid, OpIn)
		}
		actual, ok, err := scopeValue(req.ScopeName, pod)
		if err != nil || !ok {
			return false, err
		}
		return contains(req.Values, actual), nil
	case OpNotIn:
		if len(req.Values) == 0 {
			return false, fmt.Errorf("%w: %s requires values", ErrSelectorInvalid, OpNotIn)
		}
		actual, ok, err := scopeValue(req.ScopeName, pod)
		if err != nil || !ok {
			return false, err
		}
		return !contains(req.Values, actual), nil
	default:
		return false, fmt.Errorf("%w: operator %q", ErrSelectorInvalid, req.Operator)
	}
}

// scopePredicateTrue implements the Exists predicate for each scope: the
// scope "exists" when the pod currently satisfies that scope.
func scopePredicateTrue(scope string, pod *resource.Pod) (bool, error) {
	switch scope {
	case ScopeTerminating:
		return resource.IsTerminating(pod), nil
	case ScopeNotTerminating:
		return !resource.IsTerminating(pod), nil
	case ScopeBestEffort:
		return resource.IsBestEffort(pod), nil
	case ScopeNotBestEffort:
		return !resource.IsBestEffort(pod), nil
	case ScopePriorityClass:
		return pod.Spec.PriorityClassName != "", nil
	default:
		return false, fmt.Errorf("%w: unknown scope %q", ErrSelectorInvalid, scope)
	}
}

// scopeValue returns the comparable string value of a scope and whether the
// scope is present on the pod.
func scopeValue(scope string, pod *resource.Pod) (string, bool, error) {
	switch scope {
	case ScopeTerminating:
		return boolValue(resource.IsTerminating(pod)), true, nil
	case ScopeNotTerminating:
		return boolValue(!resource.IsTerminating(pod)), true, nil
	case ScopeBestEffort:
		return boolValue(resource.IsBestEffort(pod)), true, nil
	case ScopeNotBestEffort:
		return boolValue(!resource.IsBestEffort(pod)), true, nil
	case ScopePriorityClass:
		if pod.Spec.PriorityClassName == "" {
			return "", false, nil
		}
		return pod.Spec.PriorityClassName, true, nil
	default:
		return "", false, fmt.Errorf("%w: unknown scope %q", ErrSelectorInvalid, scope)
	}
}

func boolValue(v bool) string {
	if v {
		return "true"
	}
	return "false"
}

func contains(values []string, want string) bool {
	for _, v := range values {
		if v == want {
			return true
		}
	}
	return false
}
