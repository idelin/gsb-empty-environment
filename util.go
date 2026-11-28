package federation

import (
	"encoding/json"
	"math/big"
	"reflect"
)

func cloneStringMap(value map[string]any) map[string]any {
	if value == nil {
		return nil
	}
	cloned, _ := cloneJSON(value).(map[string]any)
	return cloned
}

func normalizeJSONObject(value map[string]any) (map[string]any, error) {
	if value == nil {
		return nil, nil
	}
	encoded, err := json.Marshal(value)
	if err != nil {
		return nil, err
	}
	var decoded map[string]any
	if err := decodeJSON(encoded, &decoded); err != nil {
		return nil, err
	}
	return decoded, nil
}

func cloneJSON(value any) any {
	switch typed := value.(type) {
	case map[string]any:
		out := make(map[string]any, len(typed))
		for key, child := range typed {
			out[key] = cloneJSON(child)
		}
		return out
	case []any:
		out := make([]any, len(typed))
		for i, child := range typed {
			out[i] = cloneJSON(child)
		}
		return out
	default:
		return value
	}
}

func jsonEqual(left, right any) bool {
	leftCanonical, ok := canonicalJSON(left)
	if !ok {
		return false
	}
	rightCanonical, ok := canonicalJSON(right)
	if !ok {
		return false
	}
	return reflect.DeepEqual(leftCanonical, rightCanonical)
}

func canonicalJSON(value any) (any, bool) {
	encoded, err := json.Marshal(value)
	if err != nil {
		return nil, false
	}
	var decoded any
	if err := decodeJSON(encoded, &decoded); err != nil {
		return nil, false
	}
	return canonicalValue(decoded), true
}

func canonicalValue(value any) any {
	switch typed := value.(type) {
	case json.Number:
		if rational, ok := new(big.Rat).SetString(typed.String()); ok {
			return "number:" + rational.RatString()
		}
		return "number:" + typed.String()
	case map[string]any:
		out := make(map[string]any, len(typed))
		for key, child := range typed {
			out[key] = canonicalValue(child)
		}
		return out
	case []any:
		out := make([]any, len(typed))
		for i, child := range typed {
			out[i] = canonicalValue(child)
		}
		return out
	default:
		return typed
	}
}

func containsJSON(values []any, candidate any) bool {
	for _, value := range values {
		if jsonEqual(value, candidate) {
			return true
		}
	}
	return false
}

func intersectJSON(left, right []any) []any {
	result := make([]any, 0, len(left))
	for _, value := range left {
		if containsJSON(right, value) && !containsJSON(result, value) {
			result = append(result, cloneJSON(value))
		}
	}
	return result
}

func unionJSON(left, right []any) []any {
	result := make([]any, 0, len(left)+len(right))
	for _, value := range append(append([]any(nil), left...), right...) {
		if !containsJSON(result, value) {
			result = append(result, cloneJSON(value))
		}
	}
	return result
}

func isJSONSubset(subset, superset []any) bool {
	for _, value := range subset {
		if !containsJSON(superset, value) {
			return false
		}
	}
	return true
}

func valueSatisfiesAllowed(value any, allowed []any) bool {
	if values, ok := value.([]any); ok {
		for _, item := range values {
			if !containsJSON(allowed, item) {
				return false
			}
		}
		return true
	}
	return containsJSON(allowed, value)
}

func valueSatisfiesRequired(value any, required []any) bool {
	if len(required) == 0 {
		return true
	}
	values, ok := value.([]any)
	if !ok {
		return false
	}
	for _, item := range required {
		if !containsJSON(values, item) {
			return false
		}
	}
	return true
}
