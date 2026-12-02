package pcepsec

import (
	"fmt"
	"net/netip"
)

// TenantPolicy contains exclusions that always apply to a tenant's paths.
//
// AllowAdvisoryXRO permits an ERO to use a resource named by an XRO
// subobject whose X bit marks the exclusion as advisory. By default the
// security verifier treats every XRO exclusion as a denial to avoid policy
// bypass through a mis-set X bit.
type TenantPolicy struct {
	ExcludedPrefixes []netip.Prefix
	ExcludedASNs     []uint32
	AllowAdvisoryXRO bool
}

// ValidatePath checks ERO hops against the tenant policy and XRO exclusions.
// An explicit repeated hop is treated as a loop and rejected.
func ValidatePath(policy TenantPolicy, ero *ERO, xro *XRO) error {
	if ero == nil {
		return nil
	}

	for _, prefix := range policy.ExcludedPrefixes {
		if !prefix.IsValid() {
			return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
				"tenant policy contains an invalid excluded prefix")
		}
	}

	asnPolicy := make(map[uint32]struct{}, len(policy.ExcludedASNs))
	for _, asn := range policy.ExcludedASNs {
		asnPolicy[asn] = struct{}{}
	}

	seen := make(map[string]int, len(ero.Hops))
	for index, hop := range ero.Hops {
		key := hop.key()
		if first, exists := seen[key]; exists {
			return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
				fmt.Sprintf("ERO loop: hop %d repeats hop %d (%s)", index, first, key))
		}
		seen[key] = index

		switch hop.Kind {
		case HopPrefix:
			for _, excluded := range policy.ExcludedPrefixes {
				if prefixesOverlap(hop.Prefix, excluded) {
					return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
						fmt.Sprintf("ERO hop %d prefix %s falls inside tenant-excluded prefix %s",
							index, hop.Prefix, excluded))
				}
			}
			if xro != nil {
				for _, exclusion := range xro.Exclusions {
					if exclusion.Kind != HopPrefix {
						continue
					}
					if exclusion.Mandatory || !policy.AllowAdvisoryXRO {
						if prefixesOverlap(hop.Prefix, exclusion.Prefix) {
							return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
								fmt.Sprintf("ERO hop %d prefix %s violates XRO exclusion %s",
									index, hop.Prefix, exclusion.Prefix))
						}
					}
				}
			}
		case HopASN:
			if _, excluded := asnPolicy[hop.ASN]; excluded {
				return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
					fmt.Sprintf("ERO hop %d traverses tenant-excluded AS %d", index, hop.ASN))
			}
			if xro != nil {
				for _, exclusion := range xro.Exclusions {
					if exclusion.Kind != HopASN || exclusion.ASN != hop.ASN {
						continue
					}
					if exclusion.Mandatory || !policy.AllowAdvisoryXRO {
						return newPCEPError(ErrorTypePolicyViolation, ErrorValueUnauthorizedRequest, 0,
							fmt.Sprintf("ERO hop %d traverses XRO-excluded AS %d", index, hop.ASN))
					}
				}
			}
		}
	}
	return nil
}

func prefixesOverlap(a, b netip.Prefix) bool {
	if !a.IsValid() || !b.IsValid() || a.Addr().BitLen() != b.Addr().BitLen() {
		return false
	}
	return a.Contains(b.Addr()) || b.Contains(a.Addr())
}
