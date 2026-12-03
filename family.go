package grllgr

import (
	"fmt"
	"net/netip"
)

// AFI is a BGP Address Family Identifier.
type AFI uint16

const (
	AFIIPv4 AFI = 1
	AFIIPv6 AFI = 2
)

// SAFI is a BGP Subsequent Address Family Identifier.
type SAFI uint8

const (
	SAFIUnicast SAFI = 1
)

// Family identifies an AFI/SAFI pair whose GR/LLGR state is independent.
type Family struct {
	AFI  AFI
	SAFI SAFI
}

// IPv4Unicast returns the IPv4 unicast AFI/SAFI pair.
func IPv4Unicast() Family {
	return Family{AFI: AFIIPv4, SAFI: SAFIUnicast}
}

// IPv6Unicast returns the IPv6 unicast AFI/SAFI pair.
func IPv6Unicast() Family {
	return Family{AFI: AFIIPv6, SAFI: SAFIUnicast}
}

// FamilyFromPrefix derives the unicast family for a prefix.
func FamilyFromPrefix(prefix netip.Prefix) Family {
	if prefix.Addr().BitLen() == 32 {
		return IPv4Unicast()
	}
	return IPv6Unicast()
}

// Valid reports whether both identifiers are non-zero.
func (f Family) Valid() bool {
	return f.AFI != 0 && f.SAFI != 0
}

// String returns the canonical family name.
func (f Family) String() string {
	switch f.AFI {
	case AFIIPv4:
		if f.SAFI == SAFIUnicast {
			return "ipv4-unicast"
		}
	case AFIIPv6:
		if f.SAFI == SAFIUnicast {
			return "ipv6-unicast"
		}
	}
	return fmt.Sprintf("afi-%d/safi-%d", f.AFI, f.SAFI)
}

func familyLess(a, b Family) bool {
	if a.AFI != b.AFI {
		return a.AFI < b.AFI
	}
	return a.SAFI < b.SAFI
}
