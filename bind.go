package ldapguard

import (
	"fmt"
)

// Authentication choice identifiers within BindRequest.
const (
	AuthSimple = 0 // simple [0] OCTET STRING
	AuthSASL   = 3 // sasl   [3] SaslCredentials
)

// BindRequest is a decoded LDAP BindRequest (RFC 4511 4.2).
type BindRequest struct {
	Version int64
	Name    string // bind DN (may be empty)
	// AuthChoice is AuthSimple or AuthSASL.
	AuthChoice int
	// Password holds the simple-bind password (AuthSimple only).
	Password []byte
	// SASLMechanism and SASLCredentials apply to AuthSASL.
	SASLMechanism   string
	SASLCredentials []byte
}

func (*BindRequest) protocolOp() {}

// IsAnonymous reports whether the request is an anonymous bind
// (empty name with empty simple password, or the SASL ANONYMOUS mechanism).
func (r *BindRequest) IsAnonymous() bool {
	if r.AuthChoice == AuthSimple {
		return r.Name == "" && len(r.Password) == 0
	}
	return false
}

// IsUnauthenticated reports whether the request is an RFC 4513
// unauthenticated bind: a non-empty name with an empty simple password.
func (r *BindRequest) IsUnauthenticated() bool {
	return r.AuthChoice == AuthSimple && r.Name != "" && len(r.Password) == 0
}

func parseBindRequest(t TLV, lim *Limits) (*BindRequest, error) {
	if !t.Constructed {
		return nil, fmt.Errorf("%w: BindRequest not constructed", ErrMalformed)
	}
	body := t.Value

	verTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if err := verTLV.expect(ClassUniversal, tagInteger, "BindRequest version INTEGER"); err != nil {
		return nil, err
	}
	version, err := decodeInteger(verTLV.Value)
	if err != nil {
		return nil, err
	}

	nameTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if err := nameTLV.expect(ClassUniversal, tagOctetString, "BindRequest name LDAPDN"); err != nil {
		return nil, err
	}

	authTLV, err := readChild(&body, 2, lim)
	if err != nil {
		return nil, err
	}
	if len(body) != 0 {
		return nil, fmt.Errorf("%w: trailing elements inside BindRequest", ErrMalformed)
	}

	req := &BindRequest{Version: version, Name: string(nameTLV.Value)}
	if authTLV.Class != ClassContext {
		return nil, fmt.Errorf("%w: BindRequest authentication must be context class", ErrMalformed)
	}
	switch authTLV.Tag {
	case AuthSimple:
		if authTLV.Constructed {
			return nil, fmt.Errorf("%w: simple authentication must be primitive", ErrMalformed)
		}
		req.AuthChoice = AuthSimple
		req.Password = authTLV.Value
	case AuthSASL:
		if !authTLV.Constructed {
			return nil, fmt.Errorf("%w: sasl authentication must be constructed", ErrMalformed)
		}
		req.AuthChoice = AuthSASL
		sbody := authTLV.Value
		mechTLV, err := readChild(&sbody, 3, lim)
		if err != nil {
			return nil, err
		}
		if err := mechTLV.expect(ClassUniversal, tagOctetString, "SASL mechanism"); err != nil {
			return nil, err
		}
		req.SASLMechanism = string(mechTLV.Value)
		if len(sbody) > 0 {
			credTLV, err := readChild(&sbody, 3, lim)
			if err != nil {
				return nil, err
			}
			if err := credTLV.expect(ClassUniversal, tagOctetString, "SASL credentials"); err != nil {
				return nil, err
			}
			req.SASLCredentials = credTLV.Value
		}
		if len(sbody) != 0 {
			return nil, fmt.Errorf("%w: trailing elements inside SaslCredentials", ErrMalformed)
		}
	default:
		return nil, fmt.Errorf("%w: unsupported authentication choice tag %d", ErrMalformed, authTLV.Tag)
	}
	return req, nil
}
