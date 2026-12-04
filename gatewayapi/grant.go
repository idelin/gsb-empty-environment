package gatewayapi

import "strings"

func groupMatches(actual, expected string) bool {
	// Gateway API core resources use group "". Groups are DNS-style and
	// case-insensitive in practice; folding avoids trivial casing drift.
	return strings.EqualFold(strings.TrimSpace(actual), strings.TrimSpace(expected))
}

// FindReferenceGrant returns a grant in targetNamespace that explicitly
// authorizes sourceRef to reference targetRef. The grant must live in the
// target namespace and contain matching from/to entries.
func FindReferenceGrant(
	grants []ReferenceGrant,
	targetNamespace, sourceNamespace, sourceGroup, sourceKind string,
	targetGroup, targetKind, targetName string,
) (ReferenceGrant, bool) {
	for _, grant := range grants {
		if grant.Namespace != targetNamespace {
			continue
		}
		for _, from := range grant.Spec.From {
			if !groupMatches(from.Group, sourceGroup) {
				continue
			}
			if !strings.EqualFold(from.Kind, sourceKind) {
				continue
			}
			if from.Namespace != sourceNamespace {
				continue
			}

			for _, to := range grant.Spec.To {
				if !groupMatches(to.Group, targetGroup) {
					continue
				}
				if !strings.EqualFold(to.Kind, targetKind) {
					continue
				}
				if to.Name != "" && to.Name != targetName {
					continue
				}
				return grant, true
			}
		}
	}
	return ReferenceGrant{}, false
}

// ReferenceGrantAllowed reports whether one grant authorizes the reference.
func ReferenceGrantAllowed(
	grant ReferenceGrant,
	targetNamespace, sourceNamespace, sourceGroup, sourceKind string,
	targetGroup, targetKind, targetName string,
) bool {
	_, ok := FindReferenceGrant(
		[]ReferenceGrant{grant},
		targetNamespace,
		sourceNamespace,
		sourceGroup,
		sourceKind,
		targetGroup,
		targetKind,
		targetName,
	)
	return ok
}
