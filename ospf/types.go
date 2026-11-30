package ospf

import (
	"fmt"
	"strconv"
	"strings"
)

// RouterID is a 32-bit OSPF router identifier, normally written in
// dotted-decimal notation even though it is not an IPv4 address.
type RouterID uint32

// AreaID identifies an OSPF area; AreaID 0 is the backbone area.
type AreaID uint32

// IPv4 is a 32-bit IPv4 address or masked prefix number.
type IPv4 uint32

// OSPF LSA types (RFC 2328 §4.3).
const (
	RouterLSA      uint8 = 1
	NetworkLSA     uint8 = 2
	SummaryLSA     uint8 = 3
	ASBRSummaryLSA uint8 = 4
	ASExternalLSA  uint8 = 5
)

// Router-LSA link types (RFC 2328 §A.4.2).
const (
	LinkPointToPoint uint8 = 1
	LinkTransit      uint8 = 2
	LinkStub         uint8 = 3
	LinkVirtual      uint8 = 4
)

// Protocol constants (RFC 2328).
const (
	MaxAge         uint16 = 3600
	MaxAgeDiff     uint16 = 900
	MinLSSequence  uint32 = 0x80000001
	MaxLSSequence  uint32 = 0x7fffffff
	MetricInfinity uint32 = 0x00ffffff
)

// LSAHeader carries the common 20-byte LSA header fields.
type LSAHeader struct {
	Age       uint16
	Type      uint8
	LSID      uint32
	AdvRouter RouterID
	Sequence  uint32
	Checksum  uint16
	Length    uint16
}

// RouterLink is one link description inside a Router-LSA.
type RouterLink struct {
	Type     uint8
	LinkID   uint32
	LinkData uint32
	Metric   uint16
}

// RouterLSAData holds Type 1 payload.
type RouterLSAData struct {
	Flags uint8
	Links []RouterLink
}

// NetworkLSAData holds Type 2 payload (originated by the designated router).
type NetworkLSAData struct {
	NetworkMask uint32
	Attached    []RouterID
}

// SummaryLSAData holds Type 3 (network summary) and Type 4
// (ASBR summary; NetworkMask is zero and LSID names the ASBR) payloads.
type SummaryLSAData struct {
	NetworkMask uint32
	Metric      uint32
}

// ExternalLSAData holds Type 5 AS-External payload.
type ExternalLSAData struct {
	NetworkMask       uint32
	E2                bool
	ExternalMetric    uint32
	ForwardingAddress IPv4
	ExternalRouteTag  uint32
}

// LSA is the envelope for every supported LSA type. Exactly one payload
// pointer is non-nil, matching Header.Type.
type LSA struct {
	Header   LSAHeader
	Router   *RouterLSAData
	Network  *NetworkLSAData
	Summary  *SummaryLSAData
	External *ExternalLSAData
}

// LSAKey uniquely identifies an LSA within an area's LSDB (RFC 2328 §13.1).
type LSAKey struct {
	Type      uint8
	LSID      uint32
	AdvRouter RouterID
}

// Key returns the database identity of the LSA.
func (l *LSA) Key() LSAKey {
	return LSAKey{Type: l.Header.Type, LSID: l.Header.LSID, AdvRouter: l.Header.AdvRouter}
}

// NewLSA allocates an LSA of typ with the given identity and sequence
// number and an initialized, type-appropriate payload.
func NewLSA(typ uint8, lsid uint32, adv RouterID, seq uint32) *LSA {
	l := &LSA{Header: LSAHeader{Type: typ, LSID: lsid, AdvRouter: adv, Sequence: seq}}
	switch typ {
	case RouterLSA:
		l.Router = &RouterLSAData{}
	case NetworkLSA:
		l.Network = &NetworkLSAData{}
	case SummaryLSA, ASBRSummaryLSA:
		l.Summary = &SummaryLSAData{}
	case ASExternalLSA:
		l.External = &ExternalLSAData{}
	default:
		panic(fmt.Sprintf("ospf: unsupported LSA type %d", typ))
	}
	return l
}

// WithAge sets LS age and returns the receiver for builder-style use.
func (l *LSA) WithAge(age uint16) *LSA {
	l.Header.Age = age
	return l
}

// WithChecksum sets the Fletcher checksum and returns the receiver.
func (l *LSA) WithChecksum(csum uint16) *LSA {
	l.Header.Checksum = csum
	return l
}

// ParseIPv4 parses a dotted-decimal IPv4 literal.
func ParseIPv4(s string) (IPv4, error) {
	parts := strings.Split(s, ".")
	if len(parts) != 4 {
		return 0, fmt.Errorf("ospf: invalid IPv4 address %q", s)
	}
	var addr uint32
	for _, p := range parts {
		v, err := strconv.ParseUint(p, 10, 8)
		if err != nil {
			return 0, fmt.Errorf("ospf: invalid IPv4 address %q", s)
		}
		addr = (addr << 8) | uint32(v)
	}
	return IPv4(addr), nil
}

// MustIPv4 parses s or panics; intended for test/topology literals.
func MustIPv4(s string) IPv4 {
	addr, err := ParseIPv4(s)
	if err != nil {
		panic(err)
	}
	return addr
}

// String renders the address in dotted-decimal notation.
func (a IPv4) String() string {
	return fmt.Sprintf("%d.%d.%d.%d", byte(a>>24), byte(a>>16), byte(a>>8), byte(a))
}

// MaskLen returns the number of contiguous leading one bits in mask.
func MaskLen(mask IPv4) uint8 {
	var n uint8
	for bit := uint(31); bit < 32; bit-- {
		if uint32(mask)&(1<<bit) == 0 {
			break
		}
		n++
	}
	return n
}

// Contains reports whether addr belongs to the network masked by mask.
func (pk Prefix) Contains(addr IPv4) bool {
	return uint32(addr)&uint32(pk.Mask) == uint32(pk.Network)
}

// Prefix is an IPv4 network number together with its mask.
type Prefix struct {
	Network IPv4
	Mask    IPv4
}

func prefixKey(network, mask uint32) Prefix {
	return Prefix{Network: IPv4(network & mask), Mask: IPv4(mask)}
}
