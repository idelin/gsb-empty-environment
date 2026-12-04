package prins

import (
	"fmt"
)

func applyOperation(document any, operation PatchOperation, tokens []string) (any, error) {
	value := any(nil)
	if operation.Op == PatchAdd || operation.Op == PatchReplace {
		decoded, err := decodeJSONValue(operation.Value)
		if err != nil {
			return nil, fmt.Errorf("invalid value: %w", err)
		}
		value = decoded
	}

	switch operation.Op {
	case PatchAdd:
		return addAtPath(document, tokens, value)
	case PatchReplace:
		return replaceAtPath(document, tokens, value)
	case PatchRemove:
		return removeAtPath(document, tokens)
	default:
		return nil, fmt.Errorf("unsupported operation %q", operation.Op)
	}
}

func addAtPath(node any, tokens []string, value any) (any, error) {
	if len(tokens) == 0 {
		return nil, fmt.Errorf("cannot add at the document root")
	}
	parent, err := parentAtPath(node, tokens[:len(tokens)-1])
	if err != nil {
		return nil, err
	}
	last := tokens[len(tokens)-1]
	switch container := parent.(type) {
	case map[string]any:
		container[last] = value
		return node, nil
	case []any:
		if last == "-" {
			container = append(container, value)
			return replaceSliceAtPath(node, tokens[:len(tokens)-1], container)
		}
		index, err := parseArrayIndex(last)
		if err != nil {
			return nil, err
		}
		if index > len(container) {
			return nil, fmt.Errorf("array index %d out of bounds", index)
		}
		container = append(container, nil)
		copy(container[index+1:], container[index:])
		container[index] = value
		return replaceSliceAtPath(node, tokens[:len(tokens)-1], container)
	default:
		return nil, fmt.Errorf("add target parent is not a container")
	}
}

func replaceAtPath(node any, tokens []string, value any) (any, error) {
	if len(tokens) == 0 {
		return nil, fmt.Errorf("cannot replace the document root")
	}
	parent, err := parentAtPath(node, tokens[:len(tokens)-1])
	if err != nil {
		return nil, err
	}
	last := tokens[len(tokens)-1]
	switch container := parent.(type) {
	case map[string]any:
		if _, ok := container[last]; !ok {
			return nil, fmt.Errorf("replace target does not exist")
		}
		container[last] = value
		return node, nil
	case []any:
		index, err := parseArrayIndex(last)
		if err != nil {
			return nil, err
		}
		if index >= len(container) {
			return nil, fmt.Errorf("array index %d out of bounds", index)
		}
		container[index] = value
		return node, nil
	default:
		return nil, fmt.Errorf("replace target parent is not a container")
	}
}

func removeAtPath(node any, tokens []string) (any, error) {
	if len(tokens) == 0 {
		return nil, fmt.Errorf("cannot remove the document root")
	}
	parent, err := parentAtPath(node, tokens[:len(tokens)-1])
	if err != nil {
		return nil, err
	}
	last := tokens[len(tokens)-1]
	switch container := parent.(type) {
	case map[string]any:
		if _, ok := container[last]; !ok {
			return nil, fmt.Errorf("remove target does not exist")
		}
		delete(container, last)
		return node, nil
	case []any:
		index, err := parseArrayIndex(last)
		if err != nil {
			return nil, err
		}
		if index >= len(container) {
			return nil, fmt.Errorf("array index %d out of bounds", index)
		}
		container = append(container[:index], container[index+1:]...)
		return replaceSliceAtPath(node, tokens[:len(tokens)-1], container)
	default:
		return nil, fmt.Errorf("remove target parent is not a container")
	}
}

func parentAtPath(node any, tokens []string) (any, error) {
	current := node
	for _, token := range tokens {
		switch container := current.(type) {
		case map[string]any:
			child, ok := container[token]
			if !ok {
				return nil, fmt.Errorf("path segment %q does not exist", token)
			}
			current = child
		case []any:
			index, err := parseArrayIndex(token)
			if err != nil {
				return nil, err
			}
			if index >= len(container) {
				return nil, fmt.Errorf("array index %d out of bounds", index)
			}
			current = container[index]
		default:
			return nil, fmt.Errorf("path traverses a non-container value")
		}
	}
	return current, nil
}

// replaceSliceAtPath updates a slice reached through a chain of map/slice
// parents. Appending to a slice can reallocate it, so the parent link must be
// written back.
func replaceSliceAtPath(root any, tokens []string, replacement []any) (any, error) {
	if len(tokens) == 0 {
		return replacement, nil
	}
	parent, err := parentAtPath(root, tokens[:len(tokens)-1])
	if err != nil {
		return nil, err
	}
	last := tokens[len(tokens)-1]
	switch container := parent.(type) {
	case map[string]any:
		if _, ok := container[last]; !ok {
			return nil, fmt.Errorf("path segment %q does not exist", last)
		}
		container[last] = replacement
		return root, nil
	case []any:
		index, err := parseArrayIndex(last)
		if err != nil {
			return nil, err
		}
		if index >= len(container) {
			return nil, fmt.Errorf("array index %d out of bounds", index)
		}
		container[index] = replacement
		return root, nil
	default:
		return nil, fmt.Errorf("path traverses a non-container value")
	}
}
