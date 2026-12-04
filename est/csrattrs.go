package est

import (
	"encoding/asn1"
	"errors"
	"fmt"
)

// Well-known object identifiers used by EST and PKCS #10 attribute handling.
var (
	oidChallengePassword = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 7}
	oidExtensionRequest  = asn1.ObjectIdentifier{1, 2, 840, 113549, 1, 9, 14}
	oidSubjectAltName    = asn1.ObjectIdentifier{2, 5, 29, 17}
)

// Attribute mirrors the ASN.1 structure used inside CsrAttrs (RFC 7030,
// Section 4.5.2) and the PKCS #10 Attribute structure (RFC 2986):
//
//	Attribute ::= SEQUENCE {
//	    attrType   OBJECT IDENTIFIER,
//	    attrValues SET OF ANY DEFINED BY attrType
//	}
type Attribute struct {
	Type   asn1.ObjectIdentifier
	Values []asn1.RawValue `asn1:"set"`
}

// CsrAttrs is the RFC 7030 CsrAttrs sequence returned by /csrattrs. Each
// member is either a bare OBJECT IDENTIFIER (an attribute request without
// suggested values) or an Attribute structure carrying suggested values.
//
//	CsrAttrs ::= SEQUENCE SIZE (0..max-attrs) OF AttrOrOID
//	AttrOrOID ::= OBJECT IDENTIFIER
//	            |  Attribute {{ AttrSet }}
type CsrAttrs struct {
	OIDs       []asn1.ObjectIdentifier
	Attributes []Attribute
}

// MarshalDER encodes the CsrAttrs sequence to ASN.1 DER, preserving the
// distinction between bare OIDs and Attribute structures.
func (c CsrAttrs) MarshalDER() ([]byte, error) {
	if err := validateOIDList(c.OIDs); err != nil {
		return nil, fmt.Errorf("csrattrs: marshal: %w", err)
	}

	members := make([]asn1.RawValue, 0, len(c.OIDs)+len(c.Attributes))
	for _, oid := range c.OIDs {
		raw, err := asn1.Marshal(oid)
		if err != nil {
			return nil, fmt.Errorf("csrattrs: marshal oid: %w", err)
		}
		members = append(members, asn1.RawValue{FullBytes: raw})
	}

	for _, attr := range c.Attributes {
		if len(attr.Type) == 0 {
			return nil, errors.New("csrattrs: marshal: attribute with empty OID")
		}
		raw, err := asn1.Marshal(attr)
		if err != nil {
			return nil, fmt.Errorf("csrattrs: marshal attribute: %w", err)
		}
		members = append(members, asn1.RawValue{FullBytes: raw})
	}

	der, err := asn1.Marshal(members)
	if err != nil {
		return nil, fmt.Errorf("csrattrs: marshal: %w", err)
	}
	return der, nil
}

// UnmarshalDER parses an ASN.1 DER encoded CsrAttrs sequence, separating bare
// OID members from Attribute members. Trailing data after the sequence is
// rejected.
func (c *CsrAttrs) UnmarshalDER(der []byte) error {
	var members []asn1.RawValue
	rest, err := asn1.Unmarshal(der, &members)
	if err != nil {
		return fmt.Errorf("csrattrs: unmarshal sequence: %w", err)
	}
	if len(rest) != 0 {
		return errors.New("csrattrs: unmarshal: trailing data after CsrAttrs sequence")
	}

	result := CsrAttrs{}
	for _, member := range members {
		switch {
		case member.Class == asn1.ClassUniversal && member.Tag == asn1.TagOID:
			var oid asn1.ObjectIdentifier
			if _, err := asn1.Unmarshal(member.FullBytes, &oid); err != nil {
				return fmt.Errorf("csrattrs: unmarshal oid: %w", err)
			}
			if len(oid) == 0 {
				return errors.New("csrattrs: unmarshal: empty OID member")
			}
			result.OIDs = append(result.OIDs, oid)

		case member.Class == asn1.ClassUniversal && member.Tag == asn1.TagSequence:
			var wire struct {
				Type  asn1.ObjectIdentifier
				Value asn1.RawValue
			}
			if _, err := asn1.Unmarshal(member.FullBytes, &wire); err != nil {
				return fmt.Errorf("csrattrs: unmarshal attribute: %w", err)
			}
			var values []asn1.RawValue
			rest := wire.Value.Bytes
			for len(rest) > 0 {
				var element asn1.RawValue
				var parseErr error
				rest, parseErr = asn1.Unmarshal(rest, &element)
				if parseErr != nil {
					return fmt.Errorf("csrattrs: unmarshal attribute values: %w", parseErr)
				}
				values = append(values, element)
			}
			attr := Attribute{Type: wire.Type, Values: values}
			if len(attr.Type) == 0 {
				return errors.New("csrattrs: unmarshal: attribute with empty OID")
			}
			result.Attributes = append(result.Attributes, attr)

		default:
			return fmt.Errorf("csrattrs: unmarshal: unexpected member class=%d tag=%d", member.Class, member.Tag)
		}
	}

	*c = result
	return nil
}

// HasOID reports whether the CsrAttrs sequence references the given OID,
// either as a bare OID or as the type of an Attribute structure.
func (c CsrAttrs) HasOID(oid asn1.ObjectIdentifier) bool {
	for _, candidate := range c.OIDs {
		if candidate.Equal(oid) {
			return true
		}
	}
	for _, attr := range c.Attributes {
		if attr.Type.Equal(oid) {
			return true
		}
	}
	return false
}

// Attribute returns the Attribute structure with the given type and reports
// whether it was present. Bare OID entries do not match.
func (c CsrAttrs) Attribute(oid asn1.ObjectIdentifier) (Attribute, bool) {
	for _, attr := range c.Attributes {
		if attr.Type.Equal(oid) {
			return attr, true
		}
	}
	return Attribute{}, false
}

func validateOIDList(oids []asn1.ObjectIdentifier) error {
	for _, oid := range oids {
		if len(oid) == 0 {
			return errors.New("empty OID member")
		}
	}
	return nil
}

// rawAttribute parses a PKCS #10 attribute set member.
func parseRawAttributes(rawTBS []byte) ([]Attribute, error) {
	// certificationRequestInfo as defined in RFC 2986, with attributes [0].
	var info struct {
		Version    int
		Subject    asn1.RawValue
		SPKI       asn1.RawValue
		Attributes []asn1.RawValue `asn1:"tag:0"`
	}
	if _, err := asn1.Unmarshal(rawTBS, &info); err != nil {
		return nil, fmt.Errorf("est: parse certificationRequestInfo: %w", err)
	}

	attrs := make([]Attribute, 0, len(info.Attributes))
	for _, raw := range info.Attributes {
		var wire struct {
			Type  asn1.ObjectIdentifier
			Value asn1.RawValue
		}
		if _, err := asn1.Unmarshal(raw.FullBytes, &wire); err != nil {
			return nil, fmt.Errorf("est: parse attribute: %w", err)
		}
		var values []asn1.RawValue
		restValues := wire.Value.Bytes
		for len(restValues) > 0 {
			var element asn1.RawValue
			var parseErr error
			restValues, parseErr = asn1.Unmarshal(restValues, &element)
			if parseErr != nil {
				return nil, fmt.Errorf("est: parse attribute values: %w", parseErr)
			}
			values = append(values, element)
		}
		attrs = append(attrs, Attribute{Type: wire.Type, Values: values})
	}
	return attrs, nil
}
