package jmap

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
)

// ResultReference is the RFC 8620 reference object used inside method arguments.
// Path is evaluated as an RFC 6901 JSON Pointer against the selected response
// arguments, with "*" additionally mapping through arrays (and object values as
// a convenience for created-map references).
type ResultReference struct {
	ResultOf string `json:"resultOf"`
	Name     string `json:"name,omitempty"`
	Path     string `json:"path"`
}

// ResolveReferences recursively replaces ResultReference objects in root.
// Only responses from calls earlier in the same batch are visible.
func ResolveReferences(root any, prior []MethodResponse) (any, error) {
	resolver := &referenceResolver{prior: prior}
	if arguments, ok := root.(map[string]any); ok {
		if _, isReference := parseResultReference(arguments); isReference {
			return resolver.transform(arguments)
		}
		return resolver.transformArguments(arguments)
	}
	return resolver.transform(root)
}

type referenceResolver struct {
	prior []MethodResponse
}

// transformArguments implements RFC 8620's "#argumentName" reference
// convention at the top level of a method arguments object while also
// resolving ordinary ResultReference values.
func (r *referenceResolver) transformArguments(arguments map[string]any) (map[string]any, error) {
	result := make(map[string]any, len(arguments))
	keys := make([]string, 0, len(arguments))
	for key := range arguments {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	for _, key := range keys {
		if strings.HasPrefix(key, "#") {
			realName := key[1:]
			if realName == "" {
				return nil, NewProtocolError(ErrorInvalidResultReference, "a '#'-prefixed argument must include the real argument name")
			}
			if _, exists := arguments[realName]; exists {
				return nil, NewProtocolError(ErrorInvalidArguments,
					"argument %q and its referenced form #%q must not both be present", realName, realName)
			}
			resolved, err := r.transform(arguments[key])
			if err != nil {
				return nil, err
			}
			result[realName] = resolved
			continue
		}

		resolved, err := r.transform(arguments[key])
		if err != nil {
			return nil, err
		}
		result[key] = resolved
	}
	return result, nil
}

func (r *referenceResolver) transform(value any) (any, error) {
	switch current := value.(type) {
	case map[string]any:
		if reference, ok := parseResultReference(current); ok {
			return r.resolve(reference)
		}

		keys := make([]string, 0, len(current))
		for key := range current {
			keys = append(keys, key)
		}
		sort.Strings(keys)

		result := make(map[string]any, len(current))
		for _, key := range keys {
			resolved, err := r.transform(current[key])
			if err != nil {
				return nil, fmt.Errorf("argument %q: %w", key, err)
			}
			result[key] = resolved
		}
		return result, nil
	case []any:
		result := make([]any, len(current))
		for index, item := range current {
			resolved, err := r.transform(item)
			if err != nil {
				return nil, fmt.Errorf("argument array index %d: %w", index, err)
			}
			result[index] = resolved
		}
		return result, nil
	case string:
		if strings.HasPrefix(strings.TrimSpace(current), "#backref") {
			if reference, ok := parseBackreferenceString(current); ok {
				return r.resolve(reference)
			}
		}
		return current, nil
	default:
		return value, nil
	}
}

func parseResultReference(object map[string]any) (ResultReference, bool) {
	if rawID, exists := object["resultOf"]; exists {
		callID, ok := rawID.(string)
		if !ok || callID == "" {
			return ResultReference{}, false
		}
		reference := ResultReference{ResultOf: callID}
		reference.Path, _ = object["path"].(string)
		if reference.Path == "" {
			reference.Path, _ = object["pointer"].(string)
		}
		reference.Name, _ = object["name"].(string)
		return reference, true
	}

	if rawBackref, exists := object["#backref"]; exists {
		switch backref := rawBackref.(type) {
		case map[string]any:
			return parseResultReference(backref)
		case string:
			return parseBackreferenceString(backref)
		}
	}

	return ResultReference{}, false
}

// parseBackreferenceString accepts compact test/gateway forms such as
// "call-id:/list/*/id" and "call-id /list/*/id".
func parseBackreferenceString(value string) (ResultReference, bool) {
	normalized := strings.TrimSpace(value)
	normalized = strings.TrimPrefix(normalized, "#backref")
	normalized = strings.TrimPrefix(normalized, ":")
	normalized = strings.TrimSpace(normalized)
	if normalized == "" {
		return ResultReference{}, false
	}

	if slash := strings.IndexByte(normalized, '/'); slash > 0 {
		callID := strings.Trim(normalized[:slash], ": \t")
		path := strings.TrimSpace(normalized[slash:])
		if callID != "" {
			return ResultReference{ResultOf: callID, Path: path}, true
		}
	}

	fields := strings.Fields(normalized)
	if len(fields) >= 2 {
		return ResultReference{ResultOf: fields[0], Path: fields[1]}, true
	}
	return ResultReference{ResultOf: normalized}, true
}

func (r *referenceResolver) resolve(reference ResultReference) (any, error) {
	var selected *MethodResponse
	for index := range r.prior {
		if r.prior[index].CallID == reference.ResultOf {
			selected = &r.prior[index]
			break
		}
	}
	if selected == nil {
		return nil, NewProtocolError(ErrorInvalidResultReference,
			"dangling ResultReference: no earlier method call has id %q", reference.ResultOf)
	}
	if selected.Name == "error" {
		return nil, NewProtocolError(ErrorInvalidResultReference,
			"ResultReference %q points to failed method call %q", reference.Path, reference.ResultOf)
	}
	if reference.Name != "" && reference.Name != selected.Name {
		return nil, NewProtocolError(ErrorInvalidResultReference,
			"ResultReference name mismatch: expected %q but call %q returned %q",
			reference.Name, reference.ResultOf, selected.Name)
	}

	value, err := ExtractJSONPointer(selected.Arguments, reference.Path)
	if err != nil {
		return nil, fmt.Errorf("ResultReference %q from %q: %w", reference.Path, reference.ResultOf, err)
	}
	return value, nil
}

// ParseJSONPointer parses an RFC 6901 pointer and decodes ~0/~1 escapes.
// The extended "*" token remains as a wildcard marker.
func ParseJSONPointer(pointer string) ([]string, error) {
	if pointer == "" {
		return nil, nil
	}
	if !strings.HasPrefix(pointer, "/") {
		return nil, fmt.Errorf("invalid JSON Pointer %q: must begin with '/'", pointer)
	}

	rawTokens := strings.Split(pointer[1:], "/")
	tokens := make([]string, 0, len(rawTokens))
	for _, rawToken := range rawTokens {
		for index := 0; index < len(rawToken); {
			if rawToken[index] != '~' {
				index++
				continue
			}
			if index+1 >= len(rawToken) || (rawToken[index+1] != '0' && rawToken[index+1] != '1') {
				return nil, fmt.Errorf("invalid JSON Pointer escape in token %q", rawToken)
			}
			index += 2
		}

		token := strings.ReplaceAll(rawToken, "~1", "/")
		token = strings.ReplaceAll(token, "~0", "~")
		tokens = append(tokens, token)
	}
	return tokens, nil
}

// ExtractJSONPointer evaluates a JSON Pointer against decoded JSON data.
// A "*" token maps over an array (or object values) and flattens slices
// produced by nested wildcard segments.
func ExtractJSONPointer(root any, pointer string) (any, error) {
	tokens, err := ParseJSONPointer(pointer)
	if err != nil {
		return nil, err
	}
	return walkJSONPointer(root, tokens)
}

func walkJSONPointer(current any, tokens []string) (any, error) {
	if len(tokens) == 0 {
		return current, nil
	}

	token := tokens[0]
	remaining := tokens[1:]

	if token == "*" {
		switch wildcard := current.(type) {
		case []any:
			collected := make([]any, 0, len(wildcard))
			for _, item := range wildcard {
				value, err := walkJSONPointer(item, remaining)
				if err != nil {
					return nil, err
				}
				collected = appendWildcardResult(collected, value)
			}
			return collected, nil
		case map[string]any:
			keys := make([]string, 0, len(wildcard))
			for key := range wildcard {
				keys = append(keys, key)
			}
			sort.Strings(keys)
			collected := make([]any, 0, len(keys))
			for _, key := range keys {
				value, err := walkJSONPointer(wildcard[key], remaining)
				if err != nil {
					return nil, err
				}
				collected = appendWildcardResult(collected, value)
			}
			return collected, nil
		default:
			return nil, fmt.Errorf("wildcard '*' requires an array or object, got %T", current)
		}
	}

	switch container := current.(type) {
	case map[string]any:
		child, exists := container[token]
		if !exists {
			return nil, fmt.Errorf("pointer token %q does not exist", token)
		}
		return walkJSONPointer(child, remaining)
	case []any:
		index, err := strconv.Atoi(token)
		if err != nil {
			return nil, fmt.Errorf("array pointer token %q is not an index", token)
		}
		if len(token) > 1 && token[0] == '0' {
			return nil, fmt.Errorf("array pointer index %q has a leading zero", token)
		}
		if index < 0 || index >= len(container) {
			return nil, fmt.Errorf("array index %d out of range (length %d)", index, len(container))
		}
		return walkJSONPointer(container[index], remaining)
	default:
		return nil, fmt.Errorf("cannot apply pointer token %q to %T", token, current)
	}
}

func appendWildcardResult(destination []any, value any) []any {
	if values, ok := value.([]any); ok {
		return append(destination, values...)
	}
	return append(destination, value)
}
