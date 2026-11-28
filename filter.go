package ldapguard

import (
	"errors"
	"fmt"
	"strings"
)

var (
	// ErrEmptyFilterSet indicates an and/or filter with zero members,
	// which would evaluate as an always-true injection.
	ErrEmptyFilterSet = errors.New("ldapguard: empty and/or filter set rejected")
	// ErrInvalidAttribute indicates an attribute description that is not
	// a valid RFC 4512 descr/numericoid (possible filter injection).
	ErrInvalidAttribute = errors.New("ldapguard: invalid attribute description")
	// ErrFilterTooDeep indicates filter nesting beyond Limits.MaxFilterDepth.
	ErrFilterTooDeep = errors.New("ldapguard: search filter nesting too deep")
	// ErrFilterTooLarge indicates more filter nodes than Limits.MaxFilterNodes.
	ErrFilterTooLarge = errors.New("ldapguard: search filter node budget exhausted")
)

// Substring component kinds.
const (
	SubInitial = 0
	SubAny     = 1
	SubFinal   = 2
)

// Filter is a node of a parsed search filter AST (RFC 4511 4.5.1).
type Filter interface {
	filterNode()
}

type (
	// FilterAnd matches when all children match.
	FilterAnd struct{ Children []Filter }
	// FilterOr matches when any child matches.
	FilterOr struct{ Children []Filter }
	// FilterNot negates its child.
	FilterNot struct{ Child Filter }
	// FilterEqualityMatch is (attr=value).
	FilterEqualityMatch struct {
		Attribute string
		Value     []byte
	}
	// FilterSubstrings is (attr=initial*any*final).
	FilterSubstrings struct {
		Attribute string
		Parts     []Substring
	}
	// FilterGreaterOrEqual is (attr>=value).
	FilterGreaterOrEqual struct {
		Attribute string
		Value     []byte
	}
	// FilterLessOrEqual is (attr<=value).
	FilterLessOrEqual struct {
		Attribute string
		Value     []byte
	}
	// FilterPresent is (attr=*).
	FilterPresent struct{ Attribute string }
	// FilterApproxMatch is (attr~=value).
	FilterApproxMatch struct {
		Attribute string
		Value     []byte
	}
	// FilterExtensibleMatch is (attr:dn:rule:=value) and variants.
	FilterExtensibleMatch struct {
		MatchingRule string
		Attribute    string
		Value        []byte
		DNAttributes bool
	}
)

// Substring is one component of a substring filter.
type Substring struct {
	Kind  int // SubInitial, SubAny or SubFinal
	Value []byte
}

func (*FilterAnd) filterNode()             {}
func (*FilterOr) filterNode()              {}
func (*FilterNot) filterNode()             {}
func (*FilterEqualityMatch) filterNode()   {}
func (*FilterSubstrings) filterNode()      {}
func (*FilterGreaterOrEqual) filterNode()  {}
func (*FilterLessOrEqual) filterNode()     {}
func (*FilterPresent) filterNode()         {}
func (*FilterApproxMatch) filterNode()     {}
func (*FilterExtensibleMatch) filterNode() {}

// WalkFilter visits f and every descendant node depth-first. The walk
// stops early when fn returns false.
func WalkFilter(f Filter, fn func(Filter) bool) {
	if f == nil || !fn(f) {
		return
	}
	switch n := f.(type) {
	case *FilterAnd:
		for _, c := range n.Children {
			WalkFilter(c, fn)
		}
	case *FilterOr:
		for _, c := range n.Children {
			WalkFilter(c, fn)
		}
	case *FilterNot:
		WalkFilter(n.Child, fn)
	}
}

// filterAttribute returns the attribute description referenced by f, or ""
// for composite nodes.
func filterAttribute(f Filter) string {
	switch n := f.(type) {
	case *FilterEqualityMatch:
		return n.Attribute
	case *FilterSubstrings:
		return n.Attribute
	case *FilterGreaterOrEqual:
		return n.Attribute
	case *FilterLessOrEqual:
		return n.Attribute
	case *FilterPresent:
		return n.Attribute
	case *FilterApproxMatch:
		return n.Attribute
	case *FilterExtensibleMatch:
		return n.Attribute
	}
	return ""
}

func parseFilter(t TLV, depth int, lim *Limits, budget *int) (Filter, error) {
	if depth > lim.MaxDepth {
		return nil, ErrDepthLimit
	}
	if depth > lim.MaxFilterDepth {
		return nil, ErrFilterTooDeep
	}
	*budget--
	if *budget < 0 {
		return nil, ErrFilterTooLarge
	}
	if t.Class != ClassContext {
		return nil, fmt.Errorf("%w: filter element must be context class, got class %d tag %d",
			ErrMalformed, t.Class, t.Tag)
	}
	switch t.Tag {
	case 0, 1: // and / or: SET OF Filter
		if !t.Constructed {
			return nil, fmt.Errorf("%w: and/or filter must be constructed", ErrMalformed)
		}
		body := t.Value
		var children []Filter
		for len(body) > 0 {
			childTLV, err := readChild(&body, depth+1, lim)
			if err != nil {
				return nil, err
			}
			child, err := parseFilter(childTLV, depth+1, lim, budget)
			if err != nil {
				return nil, err
			}
			children = append(children, child)
		}
		if len(children) == 0 {
			return nil, ErrEmptyFilterSet
		}
		if t.Tag == 0 {
			return &FilterAnd{Children: children}, nil
		}
		return &FilterOr{Children: children}, nil
	case 2: // not
		if !t.Constructed {
			return nil, fmt.Errorf("%w: not filter must be constructed", ErrMalformed)
		}
		body := t.Value
		childTLV, err := readChild(&body, depth+1, lim)
		if err != nil {
			return nil, err
		}
		if len(body) != 0 {
			return nil, fmt.Errorf("%w: not filter takes exactly one operand", ErrMalformed)
		}
		child, err := parseFilter(childTLV, depth+1, lim, budget)
		if err != nil {
			return nil, err
		}
		return &FilterNot{Child: child}, nil
	case 3, 5, 6, 8: // equalityMatch, greaterOrEqual, lessOrEqual, approxMatch
		attr, value, err := parseAVA(t.Value, depth, lim)
		if err != nil {
			return nil, err
		}
		switch t.Tag {
		case 3:
			return &FilterEqualityMatch{Attribute: attr, Value: value}, nil
		case 5:
			return &FilterGreaterOrEqual{Attribute: attr, Value: value}, nil
		case 6:
			return &FilterLessOrEqual{Attribute: attr, Value: value}, nil
		}
		return &FilterApproxMatch{Attribute: attr, Value: value}, nil
	case 4: // substrings
		return parseSubstringFilter(t, depth, lim)
	case 7: // present
		if t.Constructed {
			return nil, fmt.Errorf("%w: present filter must be primitive", ErrMalformed)
		}
		attr := string(t.Value)
		if !isValidAttributeDescription(attr) {
			return nil, fmt.Errorf("%w: %q", ErrInvalidAttribute, attr)
		}
		return &FilterPresent{Attribute: attr}, nil
	case 9: // extensibleMatch
		return parseExtensibleMatch(t, depth, lim)
	}
	return nil, fmt.Errorf("%w: unknown filter tag %d", ErrMalformed, t.Tag)
}

// parseAVA decodes an AttributeValueAssertion content (attributeDesc and
// assertionValue OCTET STRINGs, the enclosing SEQUENCE tag having been
// replaced by the implicit filter tag).
func parseAVA(body []byte, depth int, lim *Limits) (string, []byte, error) {
	attrTLV, err := readChild(&body, depth+1, lim)
	if err != nil {
		return "", nil, err
	}
	if err := attrTLV.expect(ClassUniversal, tagOctetString, "attributeDesc"); err != nil {
		return "", nil, err
	}
	valTLV, err := readChild(&body, depth+1, lim)
	if err != nil {
		return "", nil, err
	}
	if err := valTLV.expect(ClassUniversal, tagOctetString, "assertionValue"); err != nil {
		return "", nil, err
	}
	if len(body) != 0 {
		return "", nil, fmt.Errorf("%w: trailing elements inside AttributeValueAssertion", ErrMalformed)
	}
	attr := string(attrTLV.Value)
	if !isValidAttributeDescription(attr) {
		return "", nil, fmt.Errorf("%w: %q", ErrInvalidAttribute, attr)
	}
	return attr, valTLV.Value, nil
}

func parseSubstringFilter(t TLV, depth int, lim *Limits) (Filter, error) {
	if !t.Constructed {
		return nil, fmt.Errorf("%w: substrings filter must be constructed", ErrMalformed)
	}
	body := t.Value
	typeTLV, err := readChild(&body, depth+1, lim)
	if err != nil {
		return nil, err
	}
	if err := typeTLV.expect(ClassUniversal, tagOctetString, "substring type"); err != nil {
		return nil, err
	}
	attr := string(typeTLV.Value)
	if !isValidAttributeDescription(attr) {
		return nil, fmt.Errorf("%w: %q", ErrInvalidAttribute, attr)
	}
	seqTLV, err := readChild(&body, depth+1, lim)
	if err != nil {
		return nil, err
	}
	if err := seqTLV.expect(ClassUniversal, tagSequence, "substrings SEQUENCE"); err != nil {
		return nil, err
	}
	if len(body) != 0 {
		return nil, fmt.Errorf("%w: trailing elements inside substrings filter", ErrMalformed)
	}
	f := &FilterSubstrings{Attribute: attr}
	sbody := seqTLV.Value
	for len(sbody) > 0 {
		part, err := readChild(&sbody, depth+2, lim)
		if err != nil {
			return nil, err
		}
		if part.Class != ClassContext || part.Tag > SubFinal {
			return nil, fmt.Errorf("%w: invalid substring choice class %d tag %d",
				ErrMalformed, part.Class, part.Tag)
		}
		f.Parts = append(f.Parts, Substring{Kind: part.Tag, Value: part.Value})
	}
	if len(f.Parts) == 0 {
		return nil, fmt.Errorf("%w: substrings filter requires at least one component", ErrMalformed)
	}
	return f, nil
}

func parseExtensibleMatch(t TLV, depth int, lim *Limits) (Filter, error) {
	if !t.Constructed {
		return nil, fmt.Errorf("%w: extensibleMatch must be constructed", ErrMalformed)
	}
	f := &FilterExtensibleMatch{}
	body := t.Value
	var haveValue bool
	for len(body) > 0 {
		field, err := readChild(&body, depth+1, lim)
		if err != nil {
			return nil, err
		}
		if field.Class != ClassContext {
			return nil, fmt.Errorf("%w: extensibleMatch field must be context class", ErrMalformed)
		}
		switch field.Tag {
		case 1:
			f.MatchingRule = string(field.Value)
		case 2:
			f.Attribute = string(field.Value)
			if !isValidAttributeDescription(f.Attribute) {
				return nil, fmt.Errorf("%w: %q", ErrInvalidAttribute, f.Attribute)
			}
		case 3:
			f.Value = field.Value
			haveValue = true
		case 4:
			dn, err := decodeBoolean(field.Value)
			if err != nil {
				return nil, err
			}
			f.DNAttributes = dn
		default:
			return nil, fmt.Errorf("%w: unknown extensibleMatch field tag %d", ErrMalformed, field.Tag)
		}
	}
	if !haveValue {
		return nil, fmt.Errorf("%w: extensibleMatch missing matchValue", ErrMalformed)
	}
	return f, nil
}

// isValidAttributeDescription reports whether s is a valid RFC 4512
// attributedescription: attributetype *( ";" option ).
func isValidAttributeDescription(s string) bool {
	if s == "" {
		return false
	}
	parts := strings.Split(s, ";")
	if !isValidAttributeType(parts[0]) {
		return false
	}
	for _, opt := range parts[1:] {
		if !isKeyString(opt) {
			return false
		}
	}
	return true
}

// isValidAttributeType reports whether s is a descr (keystring) or a
// numericoid.
func isValidAttributeType(s string) bool {
	return isKeyString(s) || isNumericOID(s)
}

func isKeyString(s string) bool {
	if s == "" || !isAlpha(s[0]) {
		return false
	}
	for i := 1; i < len(s); i++ {
		c := s[i]
		if !isAlpha(c) && !isDigit(c) && c != '-' {
			return false
		}
	}
	return true
}

func isNumericOID(s string) bool {
	parts := strings.Split(s, ".")
	if len(parts) < 2 {
		return false
	}
	for _, p := range parts {
		if p == "" {
			return false
		}
		for i := 0; i < len(p); i++ {
			if !isDigit(p[i]) {
				return false
			}
		}
	}
	return true
}

func isAlpha(c byte) bool {
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
}

func isDigit(c byte) bool {
	return c >= '0' && c <= '9'
}
