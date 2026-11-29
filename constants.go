package ospfv3

import (
	"math"
	"strings"
)

// OSPFv3 constants defined by RFC 5340 and RFC 2328.
const (
	// MaxAge is the maximum value of the LS Age field.  An LSA that reaches
	// MaxAge is no longer used by SPF and is flooded until it is purged.
	MaxAge = 3600

	// MaxAgeDiff is the maximum difference in LS Age between two otherwise
	// identical LSA instances before their ages are considered different.
	MaxAgeDiff = 900

	// InitialSequenceNumber is the first sequence number used for a newly
	// originated LSA.
	InitialSequenceNumber uint32 = 0x80000001

	// MaxSequenceNumber is the largest valid LSA sequence number.
	MaxSequenceNumber uint32 = 0x7FFFFFFF

	// ReservedSequenceNumber lies outside the legal sequence space and must
	// never appear in an LSA.
	ReservedSequenceNumber uint32 = 0x80000000

	// InfiniteCost is returned for unreachable destinations.
	InfiniteCost uint32 = math.MaxUint32
)

// OSPFv3 LSA types.  The three types used by intra-area routing are Router,
// Network and Intra-Area-Prefix.
const (
	LSATypeRouter          uint16 = 0x2001
	LSATypeNetwork         uint16 = 0x2002
	LSATypeInterAreaPrefix uint16 = 0x2003
	LSATypeInterAreaRouter uint16 = 0x2004
	LSATypeASExternal      uint16 = 0x4005
	LSATypeNSSA            uint16 = 0x2007
	LSATypeLink            uint16 = 0x0008
	LSATypeIntraAreaPrefix uint16 = 0x2009
)

// Router-LSA link types (RFC 5340, Appendix A.4.3).
type RouterLinkType uint8

const (
	// LinkTypePointToPoint is a point-to-point link to another router.
	LinkTypePointToPoint RouterLinkType = 1
	// LinkTypeTransitNetwork is a link to a transit broadcast/NBMA network.
	LinkTypeTransitNetwork RouterLinkType = 2
	// LinkTypeVirtualLink is a virtual link to another router.
	LinkTypeVirtualLink RouterLinkType = 4
)

func (t RouterLinkType) String() string {
	switch t {
	case LinkTypePointToPoint:
		return "point-to-point"
	case LinkTypeTransitNetwork:
		return "transit-network"
	case LinkTypeVirtualLink:
		return "virtual-link"
	default:
		return "unknown"
	}
}

// Router-LSA flag bits (RFC 5340, Appendix A.4.3).
const (
	RouterFlagB uint8 = 1 << 0 // Area border router
	RouterFlagE uint8 = 1 << 1 // AS boundary router
	RouterFlagV uint8 = 1 << 2 // Virtual link endpoint
)

// PrefixOptions bits (RFC 5340, Appendix A.4.1.1).
const (
	// PrefixOptionNU marks a prefix that must not be used for unicast
	// forwarding.
	PrefixOptionNU uint8 = 0x01
	// PrefixOptionLA marks a prefix that is a local address of the
	// advertising router.  Its metric is treated as zero by SPF.
	PrefixOptionLA uint8 = 0x02
	// PrefixOptionP asks that the prefix be propagated into other areas.
	PrefixOptionP uint8 = 0x08
)

// PrefixOptionString renders the known PrefixOptions bits.
func PrefixOptionString(options uint8) string {
	var parts []string
	if options&PrefixOptionNU != 0 {
		parts = append(parts, "NU")
	}
	if options&PrefixOptionLA != 0 {
		parts = append(parts, "LA")
	}
	if options&PrefixOptionP != 0 {
		parts = append(parts, "P")
	}
	return strings.Join(parts, ",")
}
