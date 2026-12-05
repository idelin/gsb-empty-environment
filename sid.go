package accesscheck

import (
	"fmt"
	"strconv"
	"strings"
)

const (
	SIDRevision                    = 1
	SIDMaxSubAuthorities           = 15
	AppPackageAuthority     uint64 = 15
	MandatoryLabelAuthority uint64 = 16
	PackageSubAuthority     uint32 = 2
	CapabilitySubAuthority  uint32 = 3
)

// Well-known package and capability SIDs required by the AppContainer model.
var (
	AllApplicationPackagesSID           = MustParseSID("S-1-15-2-1")
	AllRestrictedApplicationPackagesSID = MustParseSID("S-1-15-2-2")
)

// SID models the canonical Windows identifier S-1-<RevisionAuthority>-<SubAuthorities...>.
type SID struct {
	Revision       uint8
	Authority      uint64
	SubAuthorities []uint32
}

// MustParseSID parses a canonical SID and panics on invalid input. It is intended
// for package-level well-known SIDs and tests with fixed fixtures.
func MustParseSID(text string) SID {
	parsed, err := ParseSID(text)
	if err != nil {
		panic(err)
	}
	return parsed
}

// ParseSID performs strict canonical parsing. It rejects non-decimal fields,
// leading zeroes, unsupported revisions, oversized authorities/subauthorities,
// and SIDs without at least one subauthority.
func ParseSID(text string) (SID, error) {
	if text == "" {
		return SID{}, fmt.Errorf("accesscheck: empty SID")
	}
	if !strings.HasPrefix(text, "S-") {
		return SID{}, fmt.Errorf("accesscheck: invalid SID %q: missing S- prefix", text)
	}

	parts := strings.Split(text, "-")
	if len(parts) < 4 {
		return SID{}, fmt.Errorf("accesscheck: invalid SID %q: missing authority or subauthority", text)
	}

	revisionValue, err := parseStrictDecimal(parts[1], 8)
	if err != nil {
		return SID{}, fmt.Errorf("accesscheck: invalid SID %q revision: %w", text, err)
	}
	if revisionValue != SIDRevision {
		return SID{}, fmt.Errorf("accesscheck: unsupported SID revision %d", revisionValue)
	}

	authority, err := parseStrictDecimal(parts[2], 48)
	if err != nil {
		return SID{}, fmt.Errorf("accesscheck: invalid SID %q authority: %w", text, err)
	}

	subParts := parts[3:]
	if len(subParts) > SIDMaxSubAuthorities {
		return SID{}, fmt.Errorf("accesscheck: SID %q has %d subauthorities; maximum is %d",
			text, len(subParts), SIDMaxSubAuthorities)
	}

	subAuthorities := make([]uint32, len(subParts))
	for index, part := range subParts {
		value, err := parseStrictDecimal(part, 32)
		if err != nil {
			return SID{}, fmt.Errorf("accesscheck: invalid SID %q subauthority %d: %w", text, index, err)
		}
		subAuthorities[index] = uint32(value)
	}

	return SID{
		Revision:       SIDRevision,
		Authority:      authority,
		SubAuthorities: subAuthorities,
	}, nil
}

func parseStrictDecimal(text string, bitSize int) (uint64, error) {
	if text == "" {
		return 0, fmt.Errorf("empty numeric field")
	}
	for _, char := range text {
		if char < '0' || char > '9' {
			return 0, fmt.Errorf("field %q is not a decimal number", text)
		}
	}
	if len(text) > 1 && text[0] == '0' {
		return 0, fmt.Errorf("field %q has a leading zero", text)
	}
	value, err := strconv.ParseUint(text, 10, bitSize)
	if err != nil {
		return 0, fmt.Errorf("value %q does not fit %d bits", text, bitSize)
	}
	return value, nil
}

// String returns the canonical S-1-<Authority>-<SubAuthorities...> representation.
func (sid SID) String() string {
	var builder strings.Builder
	fmt.Fprintf(&builder, "S-%d-%d", sid.Revision, sid.Authority)
	for _, subAuthority := range sid.SubAuthorities {
		fmt.Fprintf(&builder, "-%d", subAuthority)
	}
	return builder.String()
}

// Valid reports whether the SID has the supported revision and structurally valid ranges.
func (sid SID) Valid() bool {
	if sid.Revision != SIDRevision || sid.Authority > (1<<48-1) {
		return false
	}
	return len(sid.SubAuthorities) >= 1 && len(sid.SubAuthorities) <= SIDMaxSubAuthorities
}

// IsZero reports whether the SID value was never populated.
func (sid SID) IsZero() bool {
	return sid.Revision == 0 && sid.Authority == 0 && len(sid.SubAuthorities) == 0
}

// Equal compares the complete SID structure, including all subauthorities.
func (sid SID) Equal(other SID) bool {
	if sid.Revision != other.Revision || sid.Authority != other.Authority {
		return false
	}
	if len(sid.SubAuthorities) != len(other.SubAuthorities) {
		return false
	}
	for index := range sid.SubAuthorities {
		if sid.SubAuthorities[index] != other.SubAuthorities[index] {
			return false
		}
	}
	return true
}

// IsAppPackageSID reports whether the SID belongs to the S-1-15-2 package family.
func (sid SID) IsAppPackageSID() bool {
	return sid.Valid() &&
		sid.Authority == AppPackageAuthority &&
		len(sid.SubAuthorities) >= 2 &&
		sid.SubAuthorities[0] == PackageSubAuthority
}

// IsCapabilitySID reports whether the SID belongs to the S-1-15-3 capability family.
func (sid SID) IsCapabilitySID() bool {
	return sid.Valid() &&
		sid.Authority == AppPackageAuthority &&
		len(sid.SubAuthorities) >= 2 &&
		sid.SubAuthorities[0] == CapabilitySubAuthority
}

// IsMandatoryIntegritySID reports whether the SID is an S-1-16 integrity label SID.
func (sid SID) IsMandatoryIntegritySID() bool {
	return sid.Valid() && sid.Authority == MandatoryLabelAuthority && len(sid.SubAuthorities) == 1
}

// ParentPackageSID returns the direct parent in the package subauthority hierarchy.
// The fixed S-1-15-2 prefix and built-in wildcard package RIDs have no parent.
func ParentPackageSID(packageSID SID) (SID, bool) {
	if !packageSID.IsAppPackageSID() || len(packageSID.SubAuthorities) < 3 {
		return SID{}, false
	}
	parentSubAuthorities := make([]uint32, len(packageSID.SubAuthorities)-1)
	copy(parentSubAuthorities, packageSID.SubAuthorities[:len(packageSID.SubAuthorities)-1])
	return SID{
		Revision:       packageSID.Revision,
		Authority:      packageSID.Authority,
		SubAuthorities: parentSubAuthorities,
	}, true
}

// ParentPackageSID is the method form of ParentPackageSID.
func (sid SID) ParentPackageSID() (SID, bool) {
	return ParentPackageSID(sid)
}

// IsDirectPackageChild reports whether child's immediate package parent equals parent.
func IsDirectPackageChild(child, parent SID) bool {
	derivedParent, ok := ParentPackageSID(child)
	return ok && derivedParent.Equal(parent)
}

// IsPackageDescendant reports whether ancestor is a strict prefix of descendant's
// package subauthority chain.
func IsPackageDescendant(ancestor, descendant SID) bool {
	if !ancestor.IsAppPackageSID() || !descendant.IsAppPackageSID() {
		return false
	}
	ancestorParts := ancestor.SubAuthorities
	descendantParts := descendant.SubAuthorities
	if len(descendantParts) <= len(ancestorParts) {
		return false
	}
	for index := range ancestorParts {
		if descendantParts[index] != ancestorParts[index] {
			return false
		}
	}
	return true
}

func containsSID(sids []SID, target SID) bool {
	for _, sid := range sids {
		if sid.Equal(target) {
			return true
		}
	}
	return false
}
