package prins

import (
	"encoding/json"
	"fmt"
	"strings"
)

// These names are hard deny rules regardless of the negotiated IPX policy.
// Matching is case-insensitive and ignores '-' and '_' so vendor-specific
// spelling variants cannot hide authentication material.
var defaultSensitiveFields = map[string]struct{}{
	"supi":                  {},
	"gpsi":                  {},
	"suci":                  {},
	"sucid":                 {},
	"pei":                   {},
	"nai":                   {},
	"authenticationvector":  {},
	"authenticationvectors": {},
	"authvector":            {},
	"authvectors":           {},
	"authenticationdata":    {},
	"authdata":              {},
	"5gauthdata":            {},
	"rand":                  {},
	"autn":                  {},
	"xresstar":              {},
	"kausf":                 {},
	"kseaf":                 {},
	"abba":                  {},
	"sqn":                   {},
	"amfsqn":                {},
	"milenage":              {},
	"opc":                   {},
	"n32fcontextid":         {},
	"n32fmessageid":         {},
	"securitycontextid":     {},
}

type compiledRule struct {
	original   string
	tokens     []string
	operations map[PatchOp]struct{}
}

type compiledPolicy struct {
	rules []compiledRule
}

func compilePolicy(policy ModificationPolicy) (*compiledPolicy, error) {
	compiled := &compiledPolicy{rules: make([]compiledRule, 0, len(policy.Whitelist))}
	for index, entry := range policy.Whitelist {
		tokens, err := parseJSONPointer(entry.Path)
		if err != nil {
			return nil, fmt.Errorf("whitelist[%d]: %w", index, err)
		}
		if containsSensitiveToken(tokens) {
			return nil, fmt.Errorf("whitelist[%d] targets a hard-protected field", index)
		}
		if len(entry.Operations) == 0 {
			return nil, fmt.Errorf("whitelist[%d] has no operations", index)
		}
		operations := make(map[PatchOp]struct{}, len(entry.Operations))
		for _, operation := range entry.Operations {
			normalized := PatchOp(strings.ToLower(strings.TrimSpace(string(operation))))
			switch normalized {
			case PatchAdd, PatchReplace, PatchRemove:
			default:
				return nil, fmt.Errorf("whitelist[%d] contains unsupported operation %q", index, operation)
			}
			operations[normalized] = struct{}{}
		}
		compiled.rules = append(compiled.rules, compiledRule{
			original:   entry.Path,
			tokens:     tokens,
			operations: operations,
		})
	}
	return compiled, nil
}

func (p *compiledPolicy) allows(operation PatchOp, tokens []string) bool {
	for _, rule := range p.rules {
		if !pathsEqual(rule.tokens, tokens) {
			continue
		}
		if _, ok := rule.operations[operation]; ok {
			return true
		}
	}
	return false
}

func containsSensitiveToken(tokens []string) bool {
	for _, token := range tokens {
		if isSensitiveFieldName(token) {
			return true
		}
		for _, segment := range strings.Split(token, "/") {
			if isSensitiveFieldName(segment) {
				return true
			}
		}
	}
	for index := 0; index < len(tokens); index++ {
		if strings.Contains(strings.ToLower(tokens[index]), "supi") {
			return true
		}
	}
	return false
}

func isSensitiveFieldName(name string) bool {
	normalized := normalizeFieldName(name)
	if _, ok := defaultSensitiveFields[normalized]; ok {
		return true
	}
	return false
}

func normalizeFieldName(name string) string {
	name = strings.ToLower(name)
	name = strings.ReplaceAll(name, "-", "")
	name = strings.ReplaceAll(name, "_", "")
	return name
}

// sensitiveSnapshot records every hard-protected JSON subtree plus any
// application-specific pointer. Comparing before/after each operation catches
// indirect changes such as array index shifts or sensitive fields injected
// inside an otherwise allowed replacement value.
func sensitiveSnapshot(document any, explicit [][]string) (map[string]string, error) {
	snapshot := make(map[string]string)
	if err := walkSensitive(document, nil, snapshot); err != nil {
		return nil, err
	}
	for _, tokens := range explicit {
		value, ok := valueAtPath(document, tokens)
		if !ok {
			continue
		}
		encoded, err := json.Marshal(value)
		if err != nil {
			return nil, err
		}
		snapshot[encodeJSONPointer(tokens)] = string(encoded)
	}
	return snapshot, nil
}

func walkSensitive(node any, path []string, snapshot map[string]string) error {
	switch value := node.(type) {
	case map[string]any:
		for key, child := range value {
			childPath := appendPath(path, key)
			if isSensitiveFieldName(key) {
				encoded, err := json.Marshal(child)
				if err != nil {
					return err
				}
				snapshot[encodeJSONPointer(childPath)] = string(encoded)
			}
			if err := walkSensitive(child, childPath, snapshot); err != nil {
				return err
			}
		}
	case []any:
		for index, child := range value {
			childPath := appendPath(path, fmt.Sprintf("%d", index))
			if err := walkSensitive(child, childPath, snapshot); err != nil {
				return err
			}
		}
	}
	return nil
}

func appendPath(path []string, token string) []string {
	result := make([]string, len(path)+1)
	copy(result, path)
	result[len(path)] = token
	return result
}

func snapshotsEqual(left, right map[string]string) bool {
	if len(left) != len(right) {
		return false
	}
	for key, leftValue := range left {
		if rightValue, ok := right[key]; !ok || rightValue != leftValue {
			return false
		}
	}
	return true
}

func valueAtPath(document any, tokens []string) (any, bool) {
	current := document
	for _, token := range tokens {
		switch value := current.(type) {
		case map[string]any:
			child, ok := value[token]
			if !ok {
				return nil, false
			}
			current = child
		case []any:
			index, err := parseArrayIndex(token)
			if err != nil || index >= len(value) {
				return nil, false
			}
			current = value[index]
		default:
			return nil, false
		}
	}
	return current, true
}
