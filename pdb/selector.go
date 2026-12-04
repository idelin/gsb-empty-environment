package pdb

import "fmt"

// Matches reports whether the selector matches the supplied label set.
// A nil selector (or one without requirements) matches every pod.
func (s *LabelSelector) Matches(labels map[string]string) (bool, error) {
	if s == nil {
		return true, nil
	}
	for key, expected := range s.MatchLabels {
		actual, ok := labels[key]
		if !ok || actual != expected {
			return false, nil
		}
	}
	for _, req := range s.MatchExpressions {
		actual, present := labels[req.Key]
		switch req.Operator {
		case SelectorOpIn:
			if !present || !contains(req.Values, actual) {
				return false, nil
			}
		case SelectorOpNotIn:
			if present && contains(req.Values, actual) {
				return false, nil
			}
		case SelectorOpExists:
			if !present {
				return false, nil
			}
		case SelectorOpDoesNotExist:
			if present {
				return false, nil
			}
		default:
			return false, fmt.Errorf("%w: unsupported selector operator %q", ErrInvalidSpec, req.Operator)
		}
	}
	return true, nil
}

func contains(values []string, want string) bool {
	for _, value := range values {
		if value == want {
			return true
		}
	}
	return false
}

// validateSelector fails fast on PDB objects whose selector cannot be evaluated.
func validateSelector(s *LabelSelector) error {
	if s == nil {
		return nil
	}
	for _, req := range s.MatchExpressions {
		switch req.Operator {
		case SelectorOpIn, SelectorOpNotIn, SelectorOpExists, SelectorOpDoesNotExist:
		default:
			return fmt.Errorf("%w: unsupported selector operator %q", ErrInvalidSpec, req.Operator)
		}
	}
	return nil
}
