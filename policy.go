package federation

import (
	"errors"
	"fmt"
	"sort"
	"strings"
)

var policyOperators = map[string]bool{
	"value":       true,
	"add":         true,
	"default":     true,
	"one_of":      true,
	"subset_of":   true,
	"superset_of": true,
	"essential":   true,
}

// Policy is the effective metadata policy for one metadata parameter. Values
// are aligned with the OpenID Federation metadata_policy operators.
type Policy struct {
	Value      any
	Add        []any
	Default    any
	OneOf      []any
	SubsetOf   []any
	SupersetOf []any
	Essential  *bool

	hasValue      bool
	hasAdd        bool
	hasDefault    bool
	hasOneOf      bool
	hasSubsetOf   bool
	hasSupersetOf bool
}

func (policy Policy) clone() Policy {
	out := policy
	out.Value = cloneJSON(policy.Value)
	out.Add = cloneJSONSlice(policy.Add)
	out.Default = cloneJSON(policy.Default)
	out.OneOf = cloneJSONSlice(policy.OneOf)
	out.SubsetOf = cloneJSONSlice(policy.SubsetOf)
	out.SupersetOf = cloneJSONSlice(policy.SupersetOf)
	if policy.Essential != nil {
		value := *policy.Essential
		out.Essential = &value
	}
	return out
}

// MetadataPolicy maps a metadata type (for example "openid_relying_party") to
// effective parameter policies. Nested parameters use dot-separated paths.
type MetadataPolicy map[string]map[string]Policy

// MergeMetadataPolicies merges raw metadata_policy objects in trust-chain
// order, from Trust Anchor to leaf. A conflict that would relax an upstream
// constraint is rejected.
func MergeMetadataPolicies(levels []map[string]any) (MetadataPolicy, error) {
	result := make(MetadataPolicy)
	for levelIndex, rawLevel := range levels {
		if len(rawLevel) == 0 {
			continue
		}
		normalizedLevel, err := normalizeJSONObject(rawLevel)
		if err != nil {
			return nil, fmt.Errorf("metadata policy level %d: %w: %v", levelIndex, ErrPolicyConflict, err)
		}
		rules, err := parsePolicyLevel(normalizedLevel)
		if err != nil {
			return nil, fmt.Errorf("metadata policy level %d: %w", levelIndex, err)
		}
		entityTypes := sortedKeys(rules)
		for _, entityType := range entityTypes {
			parameters := sortedKeys(rules[entityType])
			for _, parameter := range parameters {
				incoming := rules[entityType][parameter]
				if result[entityType] == nil {
					result[entityType] = make(map[string]Policy)
				}
				existing, exists := result[entityType][parameter]
				merged, err := mergePolicy(existing, exists, incoming, entityType, parameter)
				if err != nil {
					return nil, fmt.Errorf("metadata policy level %d: %w", levelIndex, err)
				}
				result[entityType][parameter] = merged
			}
		}
	}
	return result, nil
}

// ApplyMetadataPolicy applies the effective policy to leaf metadata. It returns
// a defensive copy and never mutates the supplied metadata.
func ApplyMetadataPolicy(metadata map[string]any, policy MetadataPolicy) (map[string]any, error) {
	result, err := normalizeJSONObject(metadata)
	if err != nil {
		return nil, fmt.Errorf("%w: invalid metadata: %v", ErrMetadataViolation, err)
	}
	if result == nil {
		result = make(map[string]any)
	}

	entityTypes := sortedKeys(policy)
	for _, entityType := range entityTypes {
		rules := policy[entityType]
		entityMetadata, err := metadataObject(result, entityType)
		if err != nil {
			return nil, err
		}
		parameters := sortedKeys(rules)
		for _, parameter := range parameters {
			rule := rules[parameter]
			if err := applyPolicyRule(entityMetadata, parameter, rule); err != nil {
				return nil, fmt.Errorf("%s.%s: %w", entityType, parameter, err)
			}
		}
	}
	return result, nil
}

func metadataObject(metadata map[string]any, entityType string) (map[string]any, error) {
	value, exists := metadata[entityType]
	if !exists || value == nil {
		object := make(map[string]any)
		metadata[entityType] = object
		return object, nil
	}
	object, ok := value.(map[string]any)
	if !ok {
		return nil, fmt.Errorf("%w: metadata type %q is not an object", ErrMetadataViolation, entityType)
	}
	return object, nil
}

func applyPolicyRule(root map[string]any, parameter string, rule Policy) error {
	path := strings.Split(parameter, ".")
	for _, segment := range path {
		if segment == "" {
			return fmt.Errorf("%w: invalid empty metadata path segment", ErrPolicyConflict)
		}
	}

	value, present, err := getMetadataPath(root, path)
	if err != nil {
		return err
	}

	if rule.hasValue {
		if present && !jsonEqual(value, rule.Value) {
			return fmt.Errorf("%w: leaf value differs from policy value", ErrMetadataViolation)
		}
		if !present {
			if err := setMetadataPath(root, path, cloneJSON(rule.Value)); err != nil {
				return err
			}
			value = cloneJSON(rule.Value)
			present = true
		}
	}
	if rule.hasAdd && len(rule.Add) != 0 {
		added, err := addPolicyValues(value, present, rule.Add)
		if err != nil {
			return err
		}
		if !present || !jsonEqual(added, value) {
			if err := setMetadataPath(root, path, added); err != nil {
				return err
			}
			value = added
			present = true
		}
	}
	if rule.hasDefault && !present {
		if err := setMetadataPath(root, path, cloneJSON(rule.Default)); err != nil {
			return err
		}
		value = cloneJSON(rule.Default)
		present = true
	}

	if rule.Essential != nil && *rule.Essential && !present {
		return fmt.Errorf("%w: essential metadata parameter is absent", ErrMetadataViolation)
	}
	if !present {
		return nil
	}

	if rule.hasValue && !jsonEqual(value, rule.Value) {
		return fmt.Errorf("%w: leaf value differs from policy value", ErrMetadataViolation)
	}
	if rule.hasOneOf && !valueSatisfiesAllowed(value, rule.OneOf) {
		return fmt.Errorf("%w: value is not in one_of", ErrMetadataViolation)
	}
	if rule.hasSubsetOf && !valueSatisfiesAllowed(value, rule.SubsetOf) {
		return fmt.Errorf("%w: value is not a subset_of the allowed set", ErrMetadataViolation)
	}
	if rule.hasSupersetOf && !valueSatisfiesRequired(value, rule.SupersetOf) {
		return fmt.Errorf("%w: value is not a superset_of the required set", ErrMetadataViolation)
	}
	return nil
}

func addPolicyValues(existing any, present bool, additions []any) (any, error) {
	if !present {
		if allObjects(additions) {
			return mergePolicyObjects(nil, additions)
		}
		return uniqueJSON(additions), nil
	}
	if values, ok := existing.([]any); ok {
		return unionJSON(values, additions), nil
	}
	if object, ok := existing.(map[string]any); ok && allObjects(additions) {
		merged, err := mergePolicyObjects(object, additions)
		if err != nil {
			return nil, err
		}
		return merged, nil
	}
	return unionJSON([]any{existing}, additions), nil
}

func getMetadataPath(root map[string]any, path []string) (any, bool, error) {
	current := root
	for i, segment := range path {
		value, exists := current[segment]
		if i == len(path)-1 {
			if !exists || value == nil {
				return nil, false, nil
			}
			return value, exists, nil
		}
		if !exists || value == nil {
			return nil, false, nil
		}
		child, ok := value.(map[string]any)
		if !ok {
			return nil, false, fmt.Errorf("%w: metadata path %q is not an object", ErrMetadataViolation, strings.Join(path[:i+1], "."))
		}
		current = child
	}
	return nil, false, nil
}

func setMetadataPath(root map[string]any, path []string, value any) error {
	current := root
	for i, segment := range path {
		if i == len(path)-1 {
			current[segment] = value
			return nil
		}
		childValue, exists := current[segment]
		if !exists || childValue == nil {
			child := make(map[string]any)
			current[segment] = child
			current = child
			continue
		}
		child, ok := childValue.(map[string]any)
		if !ok {
			return fmt.Errorf("%w: metadata path %q is not an object", ErrMetadataViolation, strings.Join(path[:i+1], "."))
		}
		current = child
	}
	return nil
}

func parsePolicyLevel(raw map[string]any) (map[string]map[string]Policy, error) {
	result := make(map[string]map[string]Policy)
	for entityType, value := range raw {
		if entityType == "" {
			return nil, fmt.Errorf("%w: empty metadata type", ErrPolicyConflict)
		}
		entityPolicy, ok := value.(map[string]any)
		if !ok {
			return nil, fmt.Errorf("%w: metadata policy for %q must be an object", ErrPolicyConflict, entityType)
		}
		if len(entityPolicy) == 0 {
			continue
		}
		rules := make(map[string]Policy)
		for parameter, parameterPolicy := range entityPolicy {
			if parameter == "" {
				return nil, fmt.Errorf("%w: empty metadata parameter", ErrPolicyConflict)
			}
			if err := parsePolicyNode([]string{parameter}, parameterPolicy, rules); err != nil {
				return nil, err
			}
		}
		if len(rules) != 0 {
			result[entityType] = rules
		}
	}
	return result, nil
}

func parsePolicyNode(path []string, value any, out map[string]Policy) error {
	object, ok := value.(map[string]any)
	if !ok {
		return fmt.Errorf("%w: policy for %q must be an object", ErrPolicyConflict, strings.Join(path, "."))
	}
	if containsPolicyOperator(object) {
		rule, err := parsePolicyRule(object, strings.Join(path, "."))
		if err != nil {
			return err
		}
		out[strings.Join(path, ".")] = rule
		return nil
	}
	if len(object) == 0 {
		return nil
	}
	for key, child := range object {
		if key == "" {
			return fmt.Errorf("%w: empty policy path below %q", ErrPolicyConflict, strings.Join(path, "."))
		}
		if err := parsePolicyNode(append(path, key), child, out); err != nil {
			return err
		}
	}
	return nil
}

func containsPolicyOperator(object map[string]any) bool {
	for key := range object {
		if policyOperators[key] {
			return true
		}
	}
	return false
}

func parsePolicyRule(object map[string]any, path string) (Policy, error) {
	var rule Policy
	for key := range object {
		if !policyOperators[key] {
			return Policy{}, fmt.Errorf("%w: unknown policy operator %q at %q", ErrPolicyConflict, key, path)
		}
	}
	if value, exists := object["value"]; exists {
		rule.hasValue = true
		rule.Value = cloneJSON(value)
	}
	if value, exists := object["add"]; exists {
		rule.hasAdd = true
		if values, ok := value.([]any); ok {
			rule.Add = cloneJSONSlice(values)
		} else {
			rule.Add = []any{cloneJSON(value)}
		}
	}
	if value, exists := object["default"]; exists {
		rule.hasDefault = true
		rule.Default = cloneJSON(value)
	}
	var err error
	if rule.OneOf, rule.hasOneOf, err = parsePolicyArray(object, "one_of", path); err != nil {
		return Policy{}, err
	}
	if rule.SubsetOf, rule.hasSubsetOf, err = parsePolicyArray(object, "subset_of", path); err != nil {
		return Policy{}, err
	}
	if rule.SupersetOf, rule.hasSupersetOf, err = parsePolicyArray(object, "superset_of", path); err != nil {
		return Policy{}, err
	}
	if value, exists := object["essential"]; exists {
		essential, ok := value.(bool)
		if !ok {
			return Policy{}, fmt.Errorf("%w: essential at %q must be a boolean", ErrPolicyConflict, path)
		}
		rule.Essential = &essential
	}
	if err := validatePolicyRule(rule, path); err != nil {
		return Policy{}, err
	}
	return rule, nil
}

func parsePolicyArray(object map[string]any, key, path string) ([]any, bool, error) {
	value, exists := object[key]
	if !exists {
		return nil, false, nil
	}
	values, ok := value.([]any)
	if !ok {
		return nil, false, fmt.Errorf("%w: %s at %q must be an array", ErrPolicyConflict, key, path)
	}
	return cloneJSONSlice(values), true, nil
}

func mergePolicy(existing Policy, hasExisting bool, incoming Policy, entityType, parameter string) (Policy, error) {
	path := entityType + "." + parameter
	out := Policy{}
	if hasExisting {
		out = existing.clone()
	}

	if incoming.hasValue {
		if out.hasValue && !jsonEqual(out.Value, incoming.Value) {
			return Policy{}, fmt.Errorf("%w: %s value conflicts with an upstream value", ErrPolicyConflict, path)
		}
		if out.hasOneOf && !valueSatisfiesAllowed(incoming.Value, out.OneOf) {
			return Policy{}, fmt.Errorf("%w: %s value is outside an upstream one_of", ErrPolicyConflict, path)
		}
		if out.hasSubsetOf && !valueSatisfiesAllowed(incoming.Value, out.SubsetOf) {
			return Policy{}, fmt.Errorf("%w: %s value is outside an upstream subset_of", ErrPolicyConflict, path)
		}
		if out.hasSupersetOf && !valueSatisfiesRequired(incoming.Value, out.SupersetOf) {
			return Policy{}, fmt.Errorf("%w: %s value misses an upstream superset_of requirement", ErrPolicyConflict, path)
		}
		if !out.hasValue {
			out.hasValue = true
			out.Value = cloneJSON(incoming.Value)
		}
	}

	if incoming.hasAdd {
		out.hasAdd = true
		out.Add = unionJSON(out.Add, incoming.Add)
	}
	if incoming.hasDefault {
		if out.hasDefault && !jsonEqual(out.Default, incoming.Default) {
			return Policy{}, fmt.Errorf("%w: %s default conflicts with an upstream default", ErrPolicyConflict, path)
		}
		if !out.hasDefault {
			out.hasDefault = true
			out.Default = cloneJSON(incoming.Default)
		}
	}

	if incoming.hasOneOf {
		if out.hasOneOf && !isJSONSubset(incoming.OneOf, out.OneOf) {
			return Policy{}, fmt.Errorf("%w: %s one_of introduces options not allowed upstream", ErrPolicyConflict, path)
		}
		if out.hasSubsetOf && !isJSONSubset(incoming.OneOf, out.SubsetOf) {
			return Policy{}, fmt.Errorf("%w: %s one_of introduces options outside an upstream subset_of", ErrPolicyConflict, path)
		}
		if out.hasValue {
			for _, option := range incoming.OneOf {
				if !jsonEqual(option, out.Value) {
					return Policy{}, fmt.Errorf("%w: %s one_of introduces options forbidden by an upstream value", ErrPolicyConflict, path)
				}
			}
		}
		if out.hasSupersetOf {
			for _, required := range out.SupersetOf {
				if !containsJSON(incoming.OneOf, required) {
					return Policy{}, fmt.Errorf("%w: %s one_of cannot satisfy an upstream superset_of requirement", ErrPolicyConflict, path)
				}
			}
		}
		out.hasOneOf = true
		out.OneOf = cloneJSONSlice(incoming.OneOf)
	}

	if incoming.hasSubsetOf {
		if out.hasSubsetOf {
			out.SubsetOf = intersectJSON(out.SubsetOf, incoming.SubsetOf)
		} else {
			out.hasSubsetOf = true
			out.SubsetOf = cloneJSONSlice(incoming.SubsetOf)
		}
		if out.hasOneOf {
			intersection := intersectJSON(out.OneOf, out.SubsetOf)
			if len(intersection) == 0 && len(out.OneOf) != 0 {
				return Policy{}, fmt.Errorf("%w: %s one_of and subset_of have an empty intersection", ErrPolicyConflict, path)
			}
			out.OneOf = intersection
		}
	}

	if incoming.hasSupersetOf {
		if out.hasSupersetOf {
			out.SupersetOf = unionJSON(out.SupersetOf, incoming.SupersetOf)
		} else {
			out.hasSupersetOf = true
			out.SupersetOf = cloneJSONSlice(incoming.SupersetOf)
		}
		if out.hasOneOf {
			for _, required := range out.SupersetOf {
				if !containsJSON(out.OneOf, required) {
					return Policy{}, fmt.Errorf("%w: %s superset_of cannot be satisfied by one_of", ErrPolicyConflict, path)
				}
			}
		}
	}

	if incoming.Essential != nil {
		if out.Essential != nil && *out.Essential && !*incoming.Essential {
			return Policy{}, fmt.Errorf("%w: %s cannot change essential from true to false", ErrPolicyConflict, path)
		}
		value := *incoming.Essential
		if out.Essential == nil || (!*out.Essential && value) {
			out.Essential = &value
		}
	}

	if err := validatePolicyRule(out, path); err != nil {
		return Policy{}, err
	}
	return out, nil
}

func validatePolicyRule(rule Policy, path string) error {
	if rule.hasOneOf && len(rule.OneOf) == 0 {
		return fmt.Errorf("%w: %s one_of must not be empty", ErrPolicyConflict, path)
	}
	if rule.hasValue {
		if rule.hasOneOf && !valueSatisfiesAllowed(rule.Value, rule.OneOf) {
			return fmt.Errorf("%w: %s value is not permitted by one_of", ErrPolicyConflict, path)
		}
		if rule.hasSubsetOf && !valueSatisfiesAllowed(rule.Value, rule.SubsetOf) {
			return fmt.Errorf("%w: %s value is not permitted by subset_of", ErrPolicyConflict, path)
		}
		if rule.hasSupersetOf && !valueSatisfiesRequired(rule.Value, rule.SupersetOf) {
			return fmt.Errorf("%w: %s value does not satisfy superset_of", ErrPolicyConflict, path)
		}
	}
	if rule.hasDefault {
		if rule.hasOneOf && !valueSatisfiesAllowed(rule.Default, rule.OneOf) {
			return fmt.Errorf("%w: %s default is not permitted by one_of", ErrPolicyConflict, path)
		}
		if rule.hasSubsetOf && !valueSatisfiesAllowed(rule.Default, rule.SubsetOf) {
			return fmt.Errorf("%w: %s default is not permitted by subset_of", ErrPolicyConflict, path)
		}
		if rule.hasSupersetOf && !valueSatisfiesRequired(rule.Default, rule.SupersetOf) {
			return fmt.Errorf("%w: %s default does not satisfy superset_of", ErrPolicyConflict, path)
		}
	}
	if rule.hasAdd {
		if rule.hasOneOf && !valueSatisfiesAllowed(rule.Add, rule.OneOf) {
			return fmt.Errorf("%w: %s add value is not permitted by one_of", ErrPolicyConflict, path)
		}
		if rule.hasSubsetOf && !valueSatisfiesAllowed(rule.Add, rule.SubsetOf) {
			return fmt.Errorf("%w: %s add value is not permitted by subset_of", ErrPolicyConflict, path)
		}
	}
	if rule.hasSubsetOf && rule.hasSupersetOf {
		for _, required := range rule.SupersetOf {
			if !containsJSON(rule.SubsetOf, required) {
				return fmt.Errorf("%w: %s subset_of and superset_of produce an empty set", ErrPolicyConflict, path)
			}
		}
	}
	return nil
}

func cloneJSONSlice(values []any) []any {
	if values == nil {
		return nil
	}
	out := make([]any, len(values))
	for i, value := range values {
		out[i] = cloneJSON(value)
	}
	return out
}

func uniqueJSON(values []any) []any {
	out := make([]any, 0, len(values))
	for _, value := range values {
		if !containsJSON(out, value) {
			out = append(out, cloneJSON(value))
		}
	}
	return out
}

func allObjects(values []any) bool {
	if len(values) == 0 {
		return false
	}
	for _, value := range values {
		if _, ok := value.(map[string]any); !ok {
			return false
		}
	}
	return true
}

func mergePolicyObjects(base map[string]any, additions []any) (map[string]any, error) {
	out := cloneStringMap(base)
	if out == nil {
		out = make(map[string]any)
	}
	for _, addition := range additions {
		object, ok := addition.(map[string]any)
		if !ok {
			return nil, errors.New("federation: add value is not an object")
		}
		for key, value := range object {
			if existing, exists := out[key]; exists && !jsonEqual(existing, value) {
				return nil, fmt.Errorf("%w: add conflicts at key %q", ErrMetadataViolation, key)
			}
			out[key] = cloneJSON(value)
		}
	}
	return out, nil
}

func sortedKeys[V any](values map[string]V) []string {
	keys := make([]string, 0, len(values))
	for key := range values {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}
