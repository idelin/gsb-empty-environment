package httpsig

import (
	"fmt"
	"sort"
	"strconv"
	"strings"
)

// Component is the caller-friendly description of one covered component.
// Name is the component identifier (a derived "@name" or a lowercased HTTP
// field name); Params carries identifier parameters such as
// name="..." for @query-param or the Boolean req selector.
type Component struct {
	Name   string
	Params []SFParam
}

// NewComponent builds a covered component with a lowercased identifier.
func NewComponent(name string) Component {
	return Component{Name: strings.ToLower(name)}
}

// WithParam returns a copy of the component with an added parameter.
func (c Component) WithParam(key string, value any) Component {
	params := make([]SFParam, 0, len(c.Params)+1)
	params = append(params, c.Params...)
	params = append(params, SFParam{Key: key, Value: value})
	c.Params = params
	return c
}

// HeaderComponent describes a covered ordinary HTTP field.
func HeaderComponent(name string) Component { return NewComponent(name) }

// DerivedComponent describes a covered derived component such as
// "@method", "@authority", "@scheme", "@target-uri", "@request-target",
// "@path", "@query" or "@status".
func DerivedComponent(name string) Component { return NewComponent(name) }

// QueryParamComponent describes a covered "@query-param" with the required
// name parameter.
func QueryParamComponent(name string) Component {
	return NewComponent("@query-param").WithParam("name", name)
}

// ComponentRequirement is a policy minimum-coverage requirement. Requirement
// parameters are matched as exact string parameters (for example
// name="tenant" on @query-param).
type ComponentRequirement struct {
	Name   string
	Params map[string]string
}

// RequireHeader requires the named HTTP field (case-insensitive).
func RequireHeader(name string) ComponentRequirement {
	return ComponentRequirement{Name: strings.ToLower(name)}
}

// RequireDerived requires a derived component such as "@method".
func RequireDerived(name string) ComponentRequirement {
	return ComponentRequirement{Name: strings.ToLower(name)}
}

// RequireQueryParam requires "@query-param";name=name.
func RequireQueryParam(name string) ComponentRequirement {
	return ComponentRequirement{
		Name:   "@query-param",
		Params: map[string]string{"name": name},
	}
}

func (r ComponentRequirement) String() string {
	if len(r.Params) == 0 {
		return r.Name
	}
	keys := make([]string, 0, len(r.Params))
	for key := range r.Params {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	parts := make([]string, 0, len(keys))
	for _, key := range keys {
		parts = append(parts, fmt.Sprintf("%s=%q", key, r.Params[key]))
	}
	return r.Name + ";" + strings.Join(parts, ";")
}

// canonicalParamIdentity renders a parameter value for semantic identity
// comparison.
func canonicalParamIdentity(value any) string {
	switch v := value.(type) {
	case string:
		return v
	case bool:
		if v {
			return "true"
		}
		return "false"
	case int64:
		return strconv.FormatInt(v, 10)
	case int:
		return strconv.Itoa(v)
	case SFToken:
		return string(v)
	case []byte:
		return string(v)
	default:
		return fmt.Sprintf("%v", value)
	}
}

// ComponentIdentity returns the ambiguity-safe identity key of a covered
// component: lowercased name plus all parameters sorted by key with
// canonical values. Two declarations that differ only in parameter order
// or SF quoting share an identity and are treated as duplicates.
func ComponentIdentity(name string, params []SFParam) string {
	ordered := append([]SFParam(nil), params...)
	sort.SliceStable(ordered, func(i, j int) bool { return ordered[i].Key < ordered[j].Key })
	var b strings.Builder
	b.WriteString(strings.ToLower(name))
	for _, param := range ordered {
		b.WriteByte(';')
		b.WriteString(param.Key)
		b.WriteByte('=')
		b.WriteString(canonicalParamIdentity(param.Value))
	}
	return b.String()
}

// checkNoDuplicates rejects a covered list that declares the same component
// identity more than once. This closes parser-ambiguity attacks in which a
// duplicate declaration is interpreted differently by signer and verifier.
func checkNoDuplicates(label string, items []SFItem) error {
	seen := make(map[string]int, len(items))
	for i, item := range items {
		name, ok := item.Value.(string)
		if !ok {
			return fmt.Errorf("%w: label %q covered component %d is not an SF string", ErrMalformedHeader, label, i)
		}
		id := ComponentIdentity(name, item.Params)
		if first, dup := seen[id]; dup {
			return fmt.Errorf("%w: label %q repeats component %q (positions %d and %d)",
				ErrDuplicateComponent, label, id, first+1, i+1)
		}
		seen[id] = i
	}
	return nil
}

// requirementSatisfied reports whether the covered list contains the
// required component identity (subset match: extra parameters and extra
// covered components are allowed).
func requirementSatisfied(items []SFItem, requirement ComponentRequirement) bool {
	for _, item := range items {
		name, ok := item.Value.(string)
		if !ok || strings.ToLower(name) != requirement.Name {
			continue
		}
		if !paramsMatchRequirement(item.Params, requirement.Params) {
			continue
		}
		return true
	}
	return false
}

func paramsMatchRequirement(params []SFParam, wanted map[string]string) bool {
	for key, expected := range wanted {
		value, ok := ParamValue(params, key)
		if !ok {
			return false
		}
		text, ok := value.(string)
		if !ok || text != expected {
			return false
		}
	}
	return true
}

// CheckCoverage enforces the policy minimum covered set for one label.
func CheckCoverage(label string, items []SFItem, requirements []ComponentRequirement) error {
	for _, requirement := range requirements {
		if !requirementSatisfied(items, requirement) {
			return fmt.Errorf("%w: label %q must cover %s", ErrCoverage, label, requirement)
		}
	}
	return nil
}

// BuildBase constructs the RFC 9421 signature base for one signature label.
//
// Each covered component contributes one line
// "<serialized-identifier>: <component-value>" in covered-list order,
// joined by LF. The final line is "@signature-params: " followed by the
// canonical serialization of the covered inner list plus the signature
// parameters. The returned bytes contain no trailing newline.
func BuildBase(items []SFItem, signatureParams []SFParam, msg *Message) ([]byte, error) {
	var base strings.Builder
	for i, item := range items {
		identifier, err := SerializeItem(item)
		if err != nil {
			return nil, fmt.Errorf("covered component %d: %w", i, err)
		}
		name, _ := item.Value.(string)
		value, err := ComponentValue(name, item.Params, msg)
		if err != nil {
			return nil, fmt.Errorf("covered component %q: %w", name, err)
		}
		base.WriteString(identifier)
		base.WriteString(": ")
		base.WriteString(value)
		base.WriteByte('\n')
	}
	paramsLine, err := SerializeInnerList(SFInnerList{Items: items, Params: signatureParams})
	if err != nil {
		return nil, fmt.Errorf("signature-params serialization: %w", err)
	}
	base.WriteString(SerializeSFString("@signature-params"))
	base.WriteString(": ")
	base.WriteString(paramsLine)
	return []byte(base.String()), nil
}

// buildBaseFromComponents is the signer-side counterpart of BuildBase: it
// converts friendly Component values into parsed-style SF items first so
// that signer and verifier share one canonical construction path.
func buildBaseFromComponents(components []Component, signatureParams []SFParam, msg *Message) ([]byte, []SFItem, error) {
	items := make([]SFItem, 0, len(components))
	for _, component := range components {
		items = append(items, SFItem{Value: component.Name, Params: append([]SFParam(nil), component.Params...)})
	}
	base, err := BuildBase(items, signatureParams, msg)
	if err != nil {
		return nil, nil, err
	}
	return base, items, nil
}
