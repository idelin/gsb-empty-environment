package flowspec

import (
	"net/netip"
)

// Packet is the subset of an IP packet header consulted by Flow Spec
// classification. Fields are zero when not applicable to the packet.
type Packet struct {
	IPProtocol uint8
	SrcAddr    netip.Addr
	DstAddr    netip.Addr
	SrcPort    uint16
	DstPort    uint16
	ICMPType   uint8
	ICMPCode   uint8
	TCPFlags   uint16
	Length     uint16
	DSCP       uint8
	Fragment   uint8
	HasPorts   bool
	IsICMP     bool
	IsTCP      bool
}

// Match reports whether every component of the rule matches the packet. An
// empty rule matches everything.
func (r *Rule) Match(p Packet) bool {
	for _, c := range r.Components {
		if !matchComponent(r.AFI, c, p) {
			return false
		}
	}
	return true
}

func matchComponent(afi uint8, c Component, p Packet) bool {
	switch c.Type {
	case TypeDstPrefix:
		return prefixContains(c.Prefix, p.DstAddr)
	case TypeSrcPrefix:
		return prefixContains(c.Prefix, p.SrcAddr)
	case TypeIPProtocol:
		return evalExpr(c.Operands, uint32(p.IPProtocol))
	case TypePort:
		// "any port": OR of source and destination port match.
		if !p.HasPorts {
			return false
		}
		return evalExpr(c.Operands, uint32(p.SrcPort)) || evalExpr(c.Operands, uint32(p.DstPort))
	case TypeDstPort:
		if !p.HasPorts {
			return false
		}
		return evalExpr(c.Operands, uint32(p.DstPort))
	case TypeSrcPort:
		if !p.HasPorts {
			return false
		}
		return evalExpr(c.Operands, uint32(p.SrcPort))
	case TypeICMPType:
		if !p.IsICMP {
			return false
		}
		return evalExpr(c.Operands, uint32(p.ICMPType))
	case TypeICMPCode:
		if !p.IsICMP {
			return false
		}
		return evalExpr(c.Operands, uint32(p.ICMPCode))
	case TypeTCPFlags:
		return evalFlags(c.Operands, p.TCPFlags)
	case TypePacketLen:
		return evalExpr(c.Operands, uint32(p.Length))
	case TypeDSCP:
		return evalExpr(c.Operands, uint32(p.DSCP))
	case TypeFragment:
		return evalFlags(c.Operands, uint16(p.Fragment))
	default:
		return false
	}
}

func prefixContains(pref netip.Prefix, addr netip.Addr) bool {
	if !addr.IsValid() {
		return false
	}
	return pref.Contains(addr)
}

// evalExpr evaluates a scalar operand list. Operands are grouped into AND
// terms: an operand with And=true extends the current term, while an operand
// with And=false starts a new term. Terms are joined by implicit OR, giving
// AND tighter binding than OR exactly as required by RFC 8955 §4.2.2.1.
func evalExpr(ops []Operand, field uint32) bool {
	if len(ops) == 0 {
		return false
	}
	term := testScalar(ops[0], field)
	for i := 1; i < len(ops); i++ {
		ok := testScalar(ops[i], field)
		if ops[i].And {
			term = term && ok
			continue
		}
		if term {
			return true
		}
		term = ok
	}
	return term
}

func testScalar(op Operand, field uint32) bool {
	want := decodeUint(op.Value)
	var res bool
	switch op.Op {
	case OpEQ:
		res = field == want
	case OpNEQ:
		res = field != want
	case OpLT:
		res = field < want
	case OpGT:
		res = field > want
	case OpMatch:
		mask := decodeUint(op.Mask)
		res = (field & mask) == (want & mask)
	default:
		res = false
	}
	return res
}

// evalFlags evaluates a bit-mask component. MATCH operands apply (field&mask)
// == (value&mask); plain operands compare the masked flag value. The same
// AND/OR precedence as evalExpr applies.
func evalFlags(ops []Operand, field uint16) bool {
	if len(ops) == 0 {
		return false
	}
	term := testFlag(ops[0], field)
	for i := 1; i < len(ops); i++ {
		ok := testFlag(ops[i], field)
		if ops[i].And {
			term = term && ok
			continue
		}
		if term {
			return true
		}
		term = ok
	}
	return term
}

func testFlag(op Operand, field uint16) bool {
	value := uint16(decodeUint(op.Value))
	switch op.Op {
	case OpMatch:
		mask := uint16(decodeUint(op.Mask))
		return (field & mask) == (value & mask)
	case OpNEQ:
		return field != value
	default:
		return field == value
	}
}

// decodeUint interprets a big-endian byte slice as an unsigned integer.
func decodeUint(b []byte) uint32 {
	var v uint32
	for _, octet := range b {
		v = (v << 8) | uint32(octet)
	}
	return v
}
