package flowspec

import (
	"errors"
	"fmt"
	"net/netip"
)

// appendVLNum appends an RFC 8955 §4.2 variable-length integer. The value is
// rendered big-endian in the minimum number of octets needed; each octet
// except the final one has its most significant bit set.
func appendVLNum(b []byte, value uint16) []byte {
	if value == 0 {
		return append(b, 0)
	}
	var tmp [3]byte
	n := 0
	for v := value; v > 0; v >>= 7 {
		tmp[n] = byte(v & 0x7f)
		n++
	}
	// tmp holds little-endian 7-bit groups; emit high group first and mark
	// every group but the last with the continuation bit.
	for i := n - 1; i >= 0; i-- {
		octet := tmp[i]
		if i != 0 {
			octet |= 0x80
		}
		b = append(b, octet)
	}
	return b
}

// readVLNum decodes a variable-length integer and returns the number of octets
// consumed.
func readVLNum(buf []byte) (uint16, int, error) {
	var value uint16
	for i := 0; i < len(buf); i++ {
		if i >= 3 {
			return 0, 0, errors.New("flowspec: variable-length integer exceeds 16 bits")
		}
		octet := buf[i]
		value = (value << 7) | uint16(octet&0x7f)
		if octet&0x80 == 0 {
			return value, i + 1, nil
		}
	}
	return 0, 0, errors.New("flowspec: truncated variable-length integer")
}

// prefixBytes returns the masked, byte-aligned address bytes for a prefix.
func prefixBytes(p netip.Prefix) []byte {
	addr := p.Masked().Addr()
	return addr.AsSlice()
}

// marshalPrefix encodes a type-1/type-2 prefix component.
func marshalPrefix(c Component) []byte {
	bitLen := c.Prefix.Bits()
	byteLen := (bitLen + 7) / 8
	out := make([]byte, 0, byteLen+2)
	out = appendVLNum(out, uint16(byteLen+1)) // length of value: prefix-len octet + bytes
	out = append(out, byte(bitLen))
	out = append(out, prefixBytes(c.Prefix)[:byteLen]...)
	return out
}

// opNibble maps an abstract operator onto the high nibble of the first octet.
func opNibble(op Operator) (uint8, error) {
	switch op {
	case OpEQ:
		return opNibbleEQ, nil
	case OpNEQ:
		return opNibbleNEQ, nil
	case OpLT:
		return opNibbleLT, nil
	case OpGT:
		return opNibbleGT, nil
	case OpMatch:
		return opNibbleEQ, nil
	default:
		return 0, fmt.Errorf("flowspec: unknown operator %d", op)
	}
}

// marshalOperands encodes a non-prefix component value as an operand list.
func marshalOperands(c Component) ([]byte, error) {
	if len(c.Operands) == 0 {
		return nil, errEmptyOperandList
	}
	var body []byte
	for i, op := range c.Operands {
		payload, err := operandPayload(op)
		if err != nil {
			return nil, err
		}
		nibble, err := opNibble(op.Op)
		if err != nil {
			return nil, err
		}
		first := nibble | uint8(len(payload)&wireLenMask)
		if op.And {
			first |= wireAND
		}
		if i == len(c.Operands)-1 {
			first |= wireEndOfList
		}
		body = append(body, first)
		body = append(body, payload...)
	}
	return body, nil
}

// operandPayload returns the encoded value octets for an operand. OpMatch is
// encoded as Value||Mask at twice the component's natural field width, which
// keeps the framing identical to an RFC equality operand and round-trips.
func operandPayload(op Operand) ([]byte, error) {
	if op.Op == OpMatch {
		if len(op.Value) == 0 || len(op.Value) != len(op.Mask) {
			return nil, errors.New("flowspec: MATCH operand requires equal-width value and mask")
		}
		payload := make([]byte, 0, len(op.Value)+len(op.Mask))
		payload = append(payload, op.Value...)
		payload = append(payload, op.Mask...)
		return payload, nil
	}
	if len(op.Value) == 0 {
		return nil, errors.New("flowspec: operand has empty value")
	}
	return append([]byte(nil), op.Value...), nil
}

// MarshalNLRI encodes a single rule's NLRI payload (the content carried inside
// MP_REACH_NLRI). Each component is type octet, variable length, then value.
func (r *Rule) MarshalNLRI() ([]byte, error) {
	if r.AFI != AFIIPv4 && r.AFI != AFIIPv6 {
		return nil, errUnknownAFI
	}
	var out []byte
	for _, c := range r.Components {
		if c.Type < TypeDstPrefix || c.Type > MaxComponentType {
			return nil, fmt.Errorf("flowspec: component type %d out of range 1-12", c.Type)
		}
		out = append(out, c.Type)
		switch c.Type {
		case TypeDstPrefix, TypeSrcPrefix:
			if err := checkPrefixAFI(r.AFI, c.Prefix); err != nil {
				return nil, err
			}
			out = append(out, marshalPrefix(c)...)
		default:
			body, err := marshalOperands(c)
			if err != nil {
				return nil, err
			}
			out = appendVLNum(out, uint16(len(body)))
			out = append(out, body...)
		}
	}
	return out, nil
}

func checkPrefixAFI(afi uint8, p netip.Prefix) error {
	if afi == AFIIPv4 && p.Addr().Is4() {
		return nil
	}
	if afi == AFIIPv6 && p.Addr().Is6() {
		return nil
	}
	return errPrefixType
}

// UnmarshalNLRI decodes one rule from its NLRI payload. afi selects the
// address family used when interpreting prefix components.
func UnmarshalNLRI(afi uint8, data []byte) (*Rule, error) {
	if afi != AFIIPv4 && afi != AFIIPv6 {
		return nil, errUnknownAFI
	}
	r := &Rule{AFI: afi}
	pos := 0
	for pos < len(data) {
		typ := data[pos]
		pos++
		if typ < TypeDstPrefix || typ > MaxComponentType {
			return nil, fmt.Errorf("flowspec: component type %d out of range 1-12", typ)
		}
		length, n, err := readVLNum(data[pos:])
		if err != nil {
			return nil, err
		}
		pos += n
		if int(length) > len(data)-pos {
			return nil, errBadOperandLength
		}
		body := data[pos : pos+int(length)]
		pos += int(length)

		c := Component{Type: typ}
		if typ == TypeDstPrefix || typ == TypeSrcPrefix {
			c.Prefix, err = unmarshalPrefix(afi, body)
			if err != nil {
				return nil, err
			}
		} else {
			c.Operands, err = unmarshalOperands(typ, body)
			if err != nil {
				return nil, err
			}
		}
		r.Components = append(r.Components, c)
	}
	return r, nil
}

func unmarshalPrefix(afi uint8, body []byte) (netip.Prefix, error) {
	if len(body) == 0 {
		return netip.Prefix{}, errZeroLengthPrefix
	}
	bitLen := int(body[0])
	byteLen := (bitLen + 7) / 8
	if len(body)-1 < byteLen {
		return netip.Prefix{}, errTruncatedPrefix
	}
	var addr netip.Addr
	raw := body[1 : 1+byteLen]
	switch afi {
	case AFIIPv4:
		if bitLen > 32 {
			return netip.Prefix{}, errors.New("flowspec: IPv4 prefix length exceeds 32")
		}
		var b [4]byte
		copy(b[:], raw)
		addr = netip.AddrFrom4(b)
	case AFIIPv6:
		if bitLen > 128 {
			return netip.Prefix{}, errors.New("flowspec: IPv6 prefix length exceeds 128")
		}
		var b [16]byte
		copy(b[:], raw)
		addr = netip.AddrFrom16(b)
	}
	return addr.Prefix(bitLen)
}

// unmarshalOperands decodes the operand list of a non-prefix component.
func unmarshalOperands(typ uint8, body []byte) ([]Operand, error) {
	var operands []Operand
	pos := 0
	for pos < len(body) {
		first := body[pos]
		pos++
		length := int(first & wireLenMask)
		if length > len(body)-pos {
			return nil, errBadOperandLength
		}
		payload := body[pos : pos+length]
		pos += length

		op := decodeOperator(first, typ, payload)
		operand := Operand{
			And: first&wireAND != 0,
			Op:  op,
		}
		if op == OpMatch {
			half := length / 2
			operand.Value = append([]byte(nil), payload[:half]...)
			operand.Mask = append([]byte(nil), payload[half:]...)
		} else {
			operand.Value = append([]byte(nil), payload...)
		}
		operands = append(operands, operand)

		if first&wireEndOfList != 0 {
			break
		}
	}
	if len(operands) == 0 {
		return nil, errEmptyOperandList
	}
	return operands, nil
}

// decodeOperator reconstructs the abstract operator from the first octet.
func decodeOperator(first, typ uint8, payload []byte) Operator {
	notBit := first&wireNOT != 0
	if first&wireReserved != 0 {
		// Ordered family encoded in the reserved bit: NOT selects GT vs LT.
		if notBit {
			return OpGT
		}
		return OpLT
	}
	if notBit {
		return OpNEQ
	}
	// Equality framing. A double-width operand on a bit-mask component is
	// the MATCH (value & mask) form.
	if isMaskComponent(typ) && len(payload) == 2*naturalWidth(typ) {
		return OpMatch
	}
	return OpEQ
}

// isMaskComponent reports whether the component is matched through a bit mask.
func isMaskComponent(typ uint8) bool {
	return typ == TypeTCPFlags || typ == TypeFragment
}

// naturalWidth returns the canonical scalar width (in octets) of a component.
func naturalWidth(typ uint8) int {
	switch typ {
	case TypeIPProtocol, TypeICMPType, TypeICMPCode, TypeDSCP, TypeFragment:
		return 1
	case TypePort, TypeDstPort, TypeSrcPort, TypeTCPFlags:
		return 2
	case TypePacketLen:
		return 2
	default:
		return 1
	}
}

// MarshalNLRIs encodes several rules concatenated, as found in one NLRI field.
func MarshalNLRIs(rules []*Rule) ([][]byte, error) {
	out := make([][]byte, 0, len(rules))
	for _, r := range rules {
		b, err := r.MarshalNLRI()
		if err != nil {
			return nil, err
		}
		out = append(out, b)
	}
	return out, nil
}
