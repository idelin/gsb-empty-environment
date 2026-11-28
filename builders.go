package flowspec

import "net/netip"

// MustPrefix parses a CIDR or panics. It is intended for static rule tables.
func MustPrefix(cidr string) netip.Prefix {
	p, err := netip.ParsePrefix(cidr)
	if err != nil {
		panic("flowspec: invalid prefix " + cidr + ": " + err.Error())
	}
	return p.Masked()
}

// PrefixComponent builds a type-1/type-2 prefix component.
func PrefixComponent(typ uint8, prefix netip.Prefix) Component {
	return Component{Type: typ, Prefix: prefix.Masked()}
}

// Scalar encodes an unsigned scalar in exactly width octets (big-endian).
func Scalar(value uint32, width int) []byte {
	b := make([]byte, width)
	for i := width - 1; i >= 0; i-- {
		b[i] = byte(value & 0xff)
		value >>= 8
	}
	return b
}

// Eq builds an equality operand.
func Eq(value []byte) Operand { return Operand{Op: OpEQ, Value: append([]byte(nil), value...)} }

// Neq builds a negated-equality operand.
func Neq(value []byte) Operand { return Operand{Op: OpNEQ, Value: append([]byte(nil), value...)} }

// Lt builds a less-than operand.
func Lt(value []byte) Operand { return Operand{Op: OpLT, Value: append([]byte(nil), value...)} }

// Gt builds a greater-than operand.
func Gt(value []byte) Operand { return Operand{Op: OpGT, Value: append([]byte(nil), value...)} }

// Match builds a bit-mask operand of (value & mask).
func Match(value, mask []byte) Operand {
	return Operand{
		Op:    OpMatch,
		Value: append([]byte(nil), value...),
		Mask:  append([]byte(nil), mask...),
	}
}

// And marks an operand as AND-bound to its predecessor.
func (o Operand) Anded() Operand { o.And = true; return o }

// ScalarComponent builds a non-prefix component from an operand list.
func ScalarComponent(typ uint8, operands ...Operand) Component {
	return Component{Type: typ, Operands: operands}
}

// NewRule assembles a rule for an address family from its components.
func NewRule(afi uint8, originAS uint32, components ...Component) *Rule {
	return &Rule{AFI: afi, OriginAS: originAS, Components: components}
}

// WithID attaches a stable identifier and returns the rule for chaining.
func (r *Rule) WithID(id string) *Rule { r.ID = id; return r }

// WithActions attaches extended-community actions and returns the rule.
func (r *Rule) WithActions(ecs ...ExtendedCommunity) *Rule {
	r.Communities = append(r.Communities, ecs...)
	return r
}
