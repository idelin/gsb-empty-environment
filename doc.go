// Package flowspec implements RFC 8955 (Dissemination of Flow Specification
// Rules, IPv4) and RFC 8956 (Flow Specification for IPv6) entirely on top of
// the Go standard library. It has no external dependencies.
//
// The package provides four tightly scoped building blocks:
//
//   - Wire encoding/decoding of Flow Specification NLRI component types 1-12
//     together with the AND/OR/NOT operand expression model (RFC 8955 §4).
//   - The deterministic total-ordering comparator of RFC 8955 §5.1 used to
//     order rules independent of arrival time or prefix length.
//   - The RFC 8955 §6 validation procedure against a unicast RIB, including
//     longest-prefix-match lookup, more-specific sub-prefix traversal and
//     incremental revalidation after RIB changes.
//   - Extended-community traffic actions (traffic-rate, traffic-action,
//     redirect and traffic-marking), conflict handling and a packet
//     classification engine that honours the Terminal bit.
package flowspec

// AFI values carried in MP_REACH_NLRI / MP_UNREACH_NLRI.
const (
	AFIIPv4 = 1
	AFIIPv6 = 2
)

// SAFI for BGP Flow Specification routes (RFC 8955 §7).
const SAIFlowSpec = 133

// Component types as defined by RFC 8955 §4.2.1. RFC 8956 reuses the same
// component type numbering for IPv6; only the prefix encoding differs.
const (
	TypeDstPrefix  = 1  // destination IP prefix (component type 1)
	TypeSrcPrefix  = 2  // source IP prefix (component type 2)
	TypeIPProtocol = 3  // IP protocol
	TypePort       = 4  // source OR destination port ("any port")
	TypeDstPort    = 5  // destination port
	TypeSrcPort    = 6  // source port
	TypeICMPType   = 7  // ICMP type
	TypeICMPCode   = 8  // ICMP code
	TypeTCPFlags   = 9  // TCP flags (bit mask)
	TypePacketLen  = 10 // packet length
	TypeDSCP       = 11 // DSCP
	TypeFragment   = 12 // fragment flags
)

// MaxComponentType is the highest supported component type.
const MaxComponentType = TypeFragment

// IPv4 fragment flag bit masks for component type 12 (RFC 8955 §4.2.1).
const (
	FragmentDontFragment  = 0x01 // DF
	FragmentIsFragment    = 0x02 // is-a-fragment
	FragmentLastFragment  = 0x04 // last fragment
	FragmentMoreFragments = 0x08 // MF
)

// TCP flag bit masks for component type 9 (RFC 793). The value is encoded as
// two octets with the flags occupying the low-order byte.
const (
	TCPFlagFin = 0x01
	TCPFlagSyn = 0x02
	TCPFlagRst = 0x04
	TCPFlagPsh = 0x08
	TCPFlagAck = 0x10
	TCPFlagUrg = 0x20
)
