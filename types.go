package flowspec

import (
	"errors"
	"net/netip"
)

// Operator is the abstract comparison applied by a single operand. It is
// intentionally decoupled from the on-the-wire flag bits so that callers do
// not have to know the RFC 8955 §4.2.2 nibble layout.
type Operator uint8

const (
	// OpEQ matches when the field equals Value (the RFC default operator).
	OpEQ Operator = iota
	// OpNEQ matches when the field does not equal Value (RFC NOT bit).
	OpNEQ
	// OpLT matches when the field is strictly less than Value. Only the
	// packet-length component (type 10) defines ordered comparison in RFC
	// 8955 §4.2.1; it is accepted elsewhere for symmetry.
	OpLT
	// OpGT matches when the field is strictly greater than Value.
	OpGT
	// OpMatch matches when (field & Mask) == (Value & Mask). Used for the
	// TCP-flag and fragment bit-mask components.
	OpMatch
)

// First-octet flag bits for a non-prefix operand (RFC 8955 §4.2.2).
const (
	wireEndOfList = 0x80
	wireAND       = 0x40
	wireReserved  = 0x20
	wireNOT       = 0x10
	wireLenMask   = 0x0f
)

// Extended ordered-operator encoding. RFC 8955 marks 0x20 as reserved; we use
// it together with the NOT bit to carry the ordered comparisons that the
// packet-length component requires while leaving the standard EQ/NEQ framing
// byte-for-byte unchanged:
//
//	EQ   -> 0x00   NEQ -> 0x10 (RFC NOT)
//	LT   -> 0x20   GT  -> 0x30 (reserved + NOT)
const (
	opNibbleEQ  = 0x00
	opNibbleNEQ = wireNOT
	opNibbleLT  = wireReserved
	opNibbleGT  = wireReserved | wireNOT
)

// Operand is one term of the per-component operand list. RFC 8955 evaluates a
// component as a disjunction of AND-bound groups: operands with And=true bind
// tighter than the implicit OR, and OpNEQ/OpLT/OpGT negate or order the test.
type Operand struct {
	Op    Operator
	Value []byte // big-endian scalar, or flag bits for OpMatch
	Mask  []byte // only used by OpMatch; same width as Value
	And   bool   // true => joined to the previous operand with AND
}

// Component is one encoded Flow Specification NLRI component. Exactly one of
// Prefix (for types 1 and 2) or Operands (every other type) is meaningful.
type Component struct {
	Type     uint8
	Prefix   netip.Prefix
	Operands []Operand
}

// Rule is one decoded Flow Specification NLRI for either address family.
type Rule struct {
	AFI        uint8 // AFIIPv4 or AFIIPv6
	Components []Component

	// ID is an optional caller-assigned stable identifier surfaced by the
	// classification engine. It is not part of the wire encoding.
	ID string

	// OriginAS is the autonomous system that originated the Flow Spec route,
	// used by the RFC 8955 §6 validation procedure. It is control-plane state
	// rather than NLRI content.
	OriginAS uint32

	// Communities holds the raw extended-community octets attached to the
	// route. ParseActions decodes them into concrete traffic actions.
	Communities []ExtendedCommunity
}

var (
	errEmptyOperandList = errors.New("flowspec: non-prefix component has no operands")
	errBadOperandLength = errors.New("flowspec: operand length nibble exceeds remaining bytes")
	errUnknownAFI       = errors.New("flowspec: unknown AFI (must be IPv4=1 or IPv6=2)")
	errPrefixType       = errors.New("flowspec: prefix component has wrong address family")
	errZeroLengthPrefix = errors.New("flowspec: prefix component is missing its length octet")
	errTruncatedPrefix  = errors.New("flowspec: truncated prefix payload")
)

// Component returns the component of the requested type and whether it exists.
func (r *Rule) Component(typ uint8) (Component, bool) {
	for i := range r.Components {
		if r.Components[i].Type == typ {
			return r.Components[i], true
		}
	}
	return Component{}, false
}

// Has reports whether the rule carries the requested component type.
func (r *Rule) Has(typ uint8) bool {
	_, ok := r.Component(typ)
	return ok
}

// DstPrefix returns the type-1 destination prefix. The second result is false
// when the rule has no destination component, which is precisely the condition
// rejected by RFC 8955 §6.
func (r *Rule) DstPrefix() (netip.Prefix, bool) {
	c, ok := r.Component(TypeDstPrefix)
	if !ok {
		return netip.Prefix{}, false
	}
	return c.Prefix, true
}
