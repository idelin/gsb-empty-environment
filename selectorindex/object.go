package selectorindex

import (
	"errors"
	"sort"
	"strings"
)

// Object is the cache-layer record indexed by the engine. Labels are the
// Kubernetes label map. Fields may be a dotted-path string map
// (map[string]string{"status.phase": "Running"}), a nested map, or a typed
// struct with JSON tags.
type Object struct {
	ID     string
	Labels map[string]string
	Fields any
}

// NewObject creates an object with copied label map.
func NewObject(id string, labels map[string]string, fields any) *Object {
	return &Object{ID: id, Labels: cloneStringMap(labels), Fields: fields}
}

// NewFlatObject creates an object whose fields are already dotted-path scalars.
func NewFlatObject(id string, labels, fields map[string]string) *Object {
	return &Object{ID: id, Labels: cloneStringMap(labels), Fields: cloneStringMap(fields)}
}

// Label returns a label value.
func (o *Object) Label(key string) (string, bool) {
	if o == nil {
		return "", false
	}
	value, ok := o.Labels[key]
	return value, ok
}

// Field resolves a dotted field path.
func (o *Object) Field(path string) (string, bool) {
	if o == nil {
		return "", false
	}
	return ResolveFieldPath(o.Fields, path)
}

// Clone returns a deep-ish copy with copied labels and flattened scalar
// fields. Nested field values are converted to their dotted representation.
func (o *Object) Clone() *Object {
	if o == nil {
		return nil
	}
	return &Object{
		ID:     o.ID,
		Labels: cloneStringMap(o.Labels),
		Fields: FlattenFields(o.Fields),
	}
}

type objectSnapshot struct {
	id     string
	labels map[string]string
	fields map[string]string
}

func newObjectSnapshot(object *Object) (*objectSnapshot, error) {
	if object == nil {
		return nil, errors.New("selectorindex: object must not be nil")
	}
	if strings.TrimSpace(object.ID) == "" {
		return nil, errors.New("selectorindex: object ID must not be empty")
	}
	return &objectSnapshot{
		id:     object.ID,
		labels: cloneStringMap(object.Labels),
		fields: FlattenFields(object.Fields),
	}, nil
}

func (s *objectSnapshot) cloneObject() *Object {
	if s == nil {
		return nil
	}
	return &Object{
		ID:     s.id,
		Labels: cloneStringMap(s.labels),
		Fields: cloneStringMap(s.fields),
	}
}

func cloneStringMap(input map[string]string) map[string]string {
	if len(input) == 0 {
		return map[string]string{}
	}
	result := make(map[string]string, len(input))
	for key, value := range input {
		result[key] = value
	}
	return result
}

// diffStringMaps returns sorted keys whose values were added, removed, or
// changed between old and new.
func diffStringMaps(oldValues, newValues map[string]string) []string {
	changed := make(map[string]struct{})
	for key, newValue := range newValues {
		oldValue, ok := oldValues[key]
		if !ok || oldValue != newValue {
			changed[key] = struct{}{}
		}
	}
	for key := range oldValues {
		if _, ok := newValues[key]; !ok {
			changed[key] = struct{}{}
		}
	}
	result := make([]string, 0, len(changed))
	for key := range changed {
		result = append(result, key)
	}
	sort.Strings(result)
	return result
}

func mapKeysSorted[V any](input map[string]V) []string {
	keys := make([]string, 0, len(input))
	for key := range input {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	return keys
}
