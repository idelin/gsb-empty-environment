package ldapguard

import (
	"fmt"
)

// SearchRequest scopes (RFC 4511 4.5.1).
const (
	ScopeBaseObject   = 0
	ScopeSingleLevel  = 1
	ScopeWholeSubtree = 2
)

// SearchRequest is a decoded LDAP SearchRequest (RFC 4511 4.5.1).
type SearchRequest struct {
	BaseObject   string
	Scope        int64
	DerefAliases int64
	SizeLimit    int64
	TimeLimit    int64
	TypesOnly    bool
	Filter       Filter
	Attributes   []string
}

func (*SearchRequest) protocolOp() {}

func parseSearchRequest(t TLV, lim *Limits) (*SearchRequest, error) {
	if !t.Constructed {
		return nil, fmt.Errorf("%w: SearchRequest not constructed", ErrMalformed)
	}
	body := t.Value
	req := &SearchRequest{}

	baseTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if err := baseTLV.expect(ClassUniversal, tagOctetString, "SearchRequest baseObject"); err != nil {
		return nil, err
	}
	req.BaseObject = string(baseTLV.Value)

	if req.Scope, err = readEnumerated(&body, lim, "scope"); err != nil {
		return nil, err
	}
	if req.Scope < ScopeBaseObject || req.Scope > ScopeWholeSubtree {
		return nil, fmt.Errorf("%w: invalid search scope %d", ErrMalformed, req.Scope)
	}
	if req.DerefAliases, err = readEnumerated(&body, lim, "derefAliases"); err != nil {
		return nil, err
	}
	if req.DerefAliases < 0 || req.DerefAliases > 3 {
		return nil, fmt.Errorf("%w: invalid derefAliases %d", ErrMalformed, req.DerefAliases)
	}
	if req.SizeLimit, err = readNonNegInteger(&body, lim, "sizeLimit"); err != nil {
		return nil, err
	}
	if req.TimeLimit, err = readNonNegInteger(&body, lim, "timeLimit"); err != nil {
		return nil, err
	}

	typesTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if err := typesTLV.expect(ClassUniversal, tagBoolean, "SearchRequest typesOnly"); err != nil {
		return nil, err
	}
	if req.TypesOnly, err = decodeBoolean(typesTLV.Value); err != nil {
		return nil, err
	}

	filterTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	budget := lim.MaxFilterNodes
	// Filter root sits at nesting depth 2 (message -> op -> filter).
	if req.Filter, err = parseFilter(filterTLV, 2, lim, &budget); err != nil {
		return nil, err
	}

	attrsTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if err := attrsTLV.expect(ClassUniversal, tagSequence, "SearchRequest attributes"); err != nil {
		return nil, err
	}
	abody := attrsTLV.Value
	for len(abody) > 0 {
		attrTLV, err := readChild(&abody, 3, lim)
		if err != nil {
			return nil, err
		}
		if err := attrTLV.expect(ClassUniversal, tagOctetString, "attribute selector"); err != nil {
			return nil, err
		}
		attr := string(attrTLV.Value)
		// RFC 4511 also permits "*" and "+" as attribute selectors.
		if attr != "*" && attr != "+" && !isValidAttributeDescription(attr) {
			return nil, fmt.Errorf("%w: %q", ErrInvalidAttribute, attr)
		}
		req.Attributes = append(req.Attributes, attr)
	}

	if len(body) != 0 {
		return nil, fmt.Errorf("%w: trailing elements inside SearchRequest", ErrMalformed)
	}
	return req, nil
}

func readEnumerated(body *[]byte, lim *Limits, what string) (int64, error) {
	t, err := readChild(body, 2, lim)
	if err != nil {
		return 0, err
	}
	if err := t.expect(ClassUniversal, tagEnumerated, "SearchRequest "+what+" ENUMERATED"); err != nil {
		return 0, err
	}
	return decodeInteger(t.Value)
}

func readNonNegInteger(body *[]byte, lim *Limits, what string) (int64, error) {
	t, err := readChild(body, 2, lim)
	if err != nil {
		return 0, err
	}
	if err := t.expect(ClassUniversal, tagInteger, "SearchRequest "+what+" INTEGER"); err != nil {
		return 0, err
	}
	n, err := decodeInteger(t.Value)
	if err != nil {
		return 0, err
	}
	if n < 0 {
		return 0, fmt.Errorf("%w: %s must be non-negative", ErrMalformed, what)
	}
	return n, nil
}
