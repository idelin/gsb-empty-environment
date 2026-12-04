package selectorindex

// Selector combines a Kubernetes LabelSelector and a dotted-path
// FieldSelector. Both components are conjunctions; an empty component matches
// all of its dimensions.
type Selector struct {
	Label *LabelSelector
	Field *FieldSelector
}

// NewSelector creates a combined selector. Nil components are treated as
// empty selectors.
func NewSelector(label *LabelSelector, field *FieldSelector) *Selector {
	if label == nil {
		label = &LabelSelector{}
	}
	if field == nil {
		field = &FieldSelector{}
	}
	return &Selector{Label: label, Field: field}
}

// Clone returns a deep-ish copy so a long-lived subscription cannot be
// affected by later caller mutation of the parsed requirement slices.
func (s *Selector) Clone() *Selector {
	if s == nil {
		return nil
	}
	return &Selector{Label: s.Label.Clone(), Field: s.Field.Clone()}
}

// ParseSelector parses separate label and field selector expressions. Empty
// strings are valid and match everything.
func ParseSelector(labelExpression, fieldExpression string) (*Selector, error) {
	label, err := ParseLabelSelector(labelExpression)
	if err != nil {
		return nil, err
	}
	field, err := ParseFieldSelector(fieldExpression)
	if err != nil {
		return nil, err
	}
	return NewSelector(label, field), nil
}

// MustParseSelector panics on syntax/validation errors. It is intended for
// static test fixtures and application startup where invalid configuration is
// fatal.
func MustParseSelector(labelExpression, fieldExpression string) *Selector {
	selector, err := ParseSelector(labelExpression, fieldExpression)
	if err != nil {
		panic(err)
	}
	return selector
}

// Matches evaluates both selector dimensions against flattened field values.
func (s *Selector) Matches(labels map[string]string, fields map[string]string) bool {
	if s == nil {
		return true
	}
	if s.Label != nil && !s.Label.Matches(labels) {
		return false
	}
	if s.Field != nil && !s.Field.Matches(fields) {
		return false
	}
	return true
}

// MatchesObject evaluates a concrete Object, flattening nested field data.
func (s *Selector) MatchesObject(object *Object) bool {
	if object == nil {
		return false
	}
	return s.Matches(object.Labels, FlattenFields(object.Fields))
}

// IsEmpty reports whether both selector dimensions contain no requirements.
func (s *Selector) IsEmpty() bool {
	return s == nil || (len(s.Label.Requirements) == 0 && len(s.Field.Requirements) == 0)
}

// IsContradictory reports a statically impossible label conjunction.
func (s *Selector) IsContradictory() bool {
	return s != nil && s.Label != nil && s.Label.IsContradictory()
}
