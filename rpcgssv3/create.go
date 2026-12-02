package rpcgssv3

import (
	"fmt"
)

// RPCSEC_GSSv3 assertion union discriminants (RFC 7861).
type AssertionType uint32

const (
	// AssertionLabel is rpc_gss3_label (MAC label assertion).
	AssertionLabel AssertionType = 1
	// AssertionPrivilege is rpc_gss3_privs (structured privilege assertion).
	AssertionPrivilege AssertionType = 2
	// AssertionMultiPrincipal is the multi-principal assertion.
	AssertionMultiPrincipal AssertionType = 3
)

// Valid reports whether t is a supported assertion discriminant.
func (t AssertionType) Valid() bool {
	switch t {
	case AssertionLabel, AssertionPrivilege, AssertionMultiPrincipal:
		return true
	default:
		return false
	}
}

// LabelAssertion mirrors rpc_gss3_label: a label format specifier (LFS/DOI)
// and the opaque MAC label interpreted by the storage MAC model.
type LabelAssertion struct {
	Format uint32
	Label  []byte
}

// PrivilegeAssertion mirrors rpc_gss3_privs: an application-defined privilege
// list name and an opaque privilege set. In this gateway the opaque carries
// the canonical big-endian uint32 ID set via EncodePrivilegeIDs.
type PrivilegeAssertion struct {
	ListName  string
	Privilege []byte
	IDs       []uint32
}

// MultiPrincipalAssertion binds an additional internal principal to the
// composite context. Proof is an internal-principal proof token (e.g. a
// mechanism MIC/signature) validated by the injected callback.
type MultiPrincipalAssertion struct {
	Principal []byte
	Proof     []byte
}

// Assertion is one discriminated RPCSEC_GSSv3 assertion.
type Assertion struct {
	Type           AssertionType
	Label          *LabelAssertion
	Privilege      *PrivilegeAssertion
	MultiPrincipal *MultiPrincipalAssertion
}

// CreateRequest is the decoded rpc_gss3_create_args procedure payload:
// parent handle, transport channel bindings digest, requested child service
// and the assertion list.
type CreateRequest struct {
	ParentHandle    []byte
	ChannelBindings []byte
	Service         Service
	Assertions      []Assertion
}

// ParseCreateRequest decodes an rpc_gss3_create_args XDR body with limits and
// strict trailing-byte checking.
func ParseCreateRequest(body []byte, limits Limits) (*CreateRequest, error) {
	lim := limits.withDefaults()
	if lim.MaxCreateArgsBytes > 0 && len(body) > lim.MaxCreateArgsBytes {
		return nil, fmt.Errorf("%w: create args length=%d exceeds max=%d",
			ErrFieldTooLong, len(body), lim.MaxCreateArgsBytes)
	}
	d := NewDecoder(body)

	parentHandle, err := d.Opaque(lim.MaxHandleBytes)
	if err != nil {
		return nil, fmt.Errorf("create parent handle: %w", err)
	}
	cb, err := d.Opaque(lim.MaxCBindingBytes)
	if err != nil {
		return nil, fmt.Errorf("create channel bindings: %w", err)
	}
	serviceValue, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("create service: %w", err)
	}
	service := Service(serviceValue)
	if !service.Valid() {
		return nil, fmt.Errorf("%w: create service=%d", ErrUnknownService, serviceValue)
	}
	count, err := d.U32()
	if err != nil {
		return nil, fmt.Errorf("create assertion count: %w", err)
	}
	if int(count) > lim.MaxAssertions {
		return nil, fmt.Errorf("%w: count=%d max=%d", ErrTooManyAssertions, count, lim.MaxAssertions)
	}

	req := &CreateRequest{
		ParentHandle:    parentHandle,
		ChannelBindings: cb,
		Service:         service,
		Assertions:      make([]Assertion, 0, count),
	}
	for i := uint32(0); i < count; i++ {
		assertion, err := parseAssertion(d, lim)
		if err != nil {
			return nil, fmt.Errorf("assertion[%d]: %w", i, err)
		}
		req.Assertions = append(req.Assertions, assertion)
	}
	if d.Remaining() != 0 {
		return nil, fmt.Errorf("%w: %d trailing bytes after create args", ErrBadRPCHeader, d.Remaining())
	}
	return req, nil
}

func parseAssertion(d *Decoder, lim Limits) (Assertion, error) {
	tagValue, err := d.U32()
	if err != nil {
		return Assertion{}, err
	}
	tag := AssertionType(tagValue)
	if !tag.Valid() {
		return Assertion{}, fmt.Errorf("%w: discriminant=%d", ErrUnknownAssertion, tagValue)
	}
	switch tag {
	case AssertionLabel:
		format, err := d.U32()
		if err != nil {
			return Assertion{}, err
		}
		label, err := d.Opaque(lim.MaxLabelBytes)
		if err != nil {
			return Assertion{}, err
		}
		if len(label) == 0 {
			return Assertion{}, fmt.Errorf("label assertion has empty label")
		}
		return Assertion{Type: tag, Label: &LabelAssertion{Format: format, Label: label}}, nil

	case AssertionPrivilege:
		listName, err := d.String(lim.MaxListNameBytes)
		if err != nil {
			return Assertion{}, err
		}
		priv, err := d.Opaque(lim.MaxPrivilegeBytes)
		if err != nil {
			return Assertion{}, err
		}
		ids, err := DecodePrivilegeIDs(priv)
		if err != nil {
			return Assertion{}, err
		}
		return Assertion{
			Type:      tag,
			Privilege: &PrivilegeAssertion{ListName: listName, Privilege: priv, IDs: ids},
		}, nil

	case AssertionMultiPrincipal:
		principal, err := d.Opaque(lim.MaxPrincipalBytes)
		if err != nil {
			return Assertion{}, err
		}
		proof, err := d.Opaque(lim.MaxProofBytes)
		if err != nil {
			return Assertion{}, err
		}
		if len(principal) == 0 {
			return Assertion{}, fmt.Errorf("multi-principal assertion has empty principal")
		}
		if len(proof) == 0 {
			return Assertion{}, fmt.Errorf("multi-principal assertion has empty proof")
		}
		return Assertion{
			Type:           tag,
			MultiPrincipal: &MultiPrincipalAssertion{Principal: principal, Proof: proof},
		}, nil
	default:
		// unreachable due to Valid
		return Assertion{}, fmt.Errorf("%w: %d", ErrUnknownAssertion, tagValue)
	}
}

// EncodeCreateReply builds the XDR body of an rpc_gss3_create result carrying
// the allocated child handle. It is provided for gateway reply builders.
func EncodeCreateReply(childHandle []byte) []byte {
	return NewEncoder().Opaque(childHandle).Bytes()
}
