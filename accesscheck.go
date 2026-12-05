package accesscheck

import "fmt"

// AccessStatus is the authoritative verdict string.
type AccessStatus string

const (
	ACCESS_ALLOWED AccessStatus = "ACCESS_ALLOWED"
	ACCESS_DENIED  AccessStatus = "ACCESS_DENIED"
)

// DenialReason identifies the invariant that produced a denial.
type DenialReason string

const (
	ReasonNone               DenialReason = ""
	ReasonInvalidInput       DenialReason = "invalid-input"
	ReasonMandatoryIntegrity DenialReason = "mandatory-integrity-label"
	ReasonDACL               DenialReason = "dacl-coverage"
	ReasonFirstGate          DenialReason = "appcontainer-user-group-gate"
	ReasonSecondGate         DenialReason = "appcontainer-package-capability-gate"
	ReasonLPACSecondGate     DenialReason = "lpac-package-capability-gate"
)

// GateResult describes one DACL principal gate.
type GateResult struct {
	Pass    bool
	Granted AccessMask
	Denied  AccessMask
	Missing AccessMask
}

// Decision is the complete AccessCheck verdict and diagnostic mask accounting.
type Decision struct {
	Allowed          bool
	Status           AccessStatus
	Reason           DenialReason
	Desired          AccessMask
	Granted          AccessMask
	Denied           AccessMask
	IntegrityBlocked AccessMask
	FirstGate        *GateResult
	SecondGate       *GateResult
}

// AccessCheck evaluates a Windows-like token against a security descriptor.
//
// Evaluation order is: strict input validation, mandatory integrity control,
// then DACL evaluation. AppContainer and LPAC tokens require two independent
// full-coverage gates: user/regular groups and package/capability principals.
func AccessCheck(token AccessToken, descriptor SecurityDescriptor, desiredAccess AccessMask) Decision {
	decision := Decision{Desired: desiredAccess}

	if err := validateAccessCheckInput(token, descriptor); err != nil {
		decision.Status = ACCESS_DENIED
		decision.Reason = ReasonInvalidInput
		return decision
	}

	blockedByIntegrity, integrityValid := mandatoryIntegrityBlock(token, descriptor, desiredAccess)
	if !integrityValid {
		decision.Status = ACCESS_DENIED
		decision.Reason = ReasonInvalidInput
		return decision
	}
	if blockedByIntegrity != 0 {
		decision.Status = ACCESS_DENIED
		decision.Reason = ReasonMandatoryIntegrity
		decision.IntegrityBlocked = blockedByIntegrity
		return decision
	}

	firstGate := evaluateUserGroupGate(token, descriptor, desiredAccess)
	decision.FirstGate = &firstGate

	if !token.IsAppContainer && !token.IsLPAC {
		decision.Granted = firstGate.Granted
		decision.Denied = firstGate.Denied
		if firstGate.Pass {
			markAllowed(&decision)
		} else {
			markDenied(&decision, ReasonDACL)
		}
		return decision
	}

	secondGate := evaluatePackageCapabilityGate(token, descriptor, desiredAccess)
	decision.SecondGate = &secondGate
	decision.Denied = firstGate.Denied | secondGate.Denied

	if !firstGate.Pass {
		markDenied(&decision, ReasonFirstGate)
		return decision
	}
	if !secondGate.Pass {
		reason := ReasonSecondGate
		if token.IsLPAC {
			reason = ReasonLPACSecondGate
		}
		markDenied(&decision, reason)
		return decision
	}

	decision.Granted = desiredAccess
	markAllowed(&decision)
	return decision
}

func validateAccessCheckInput(token AccessToken, descriptor SecurityDescriptor) error {
	if !token.User.Valid() {
		return fmt.Errorf("token user SID is invalid")
	}
	for index, group := range token.Groups {
		if !group.SID.Valid() {
			return fmt.Errorf("token group %d has an invalid SID", index)
		}
	}
	if !token.PackageSID.IsZero() && !token.PackageSID.Valid() {
		return fmt.Errorf("token PackageSID is invalid")
	}
	for index, capability := range token.CapabilitySIDs {
		if !capability.Valid() {
			return fmt.Errorf("token capability SID %d is invalid", index)
		}
	}
	if !descriptor.Owner.IsZero() && !descriptor.Owner.Valid() {
		return fmt.Errorf("security descriptor owner SID is invalid")
	}
	if descriptor.IntegrityLabel != nil {
		if _, ok := descriptor.IntegrityLabel.Level.rank(); !ok {
			return fmt.Errorf("security descriptor integrity level is invalid")
		}
	}
	if token.IntegrityLevel != "" {
		if _, ok := token.IntegrityLevel.rank(); !ok {
			return fmt.Errorf("token integrity level is invalid")
		}
	}
	if descriptor.DACL != nil {
		for index, ace := range descriptor.DACL.ACEs {
			if ace.Type != ACCESS_ALLOWED_ACE_TYPE && ace.Type != ACCESS_DENIED_ACE_TYPE {
				return fmt.Errorf("DACL ACE %d has unsupported type %d", index, ace.Type)
			}
			if !ace.SID.Valid() {
				return fmt.Errorf("DACL ACE %d has an invalid SID", index)
			}
		}
	}
	return nil
}

func markAllowed(decision *Decision) {
	decision.Allowed = true
	decision.Status = ACCESS_ALLOWED
	decision.Reason = ReasonNone
}

func markDenied(decision *Decision, reason DenialReason) {
	decision.Allowed = false
	decision.Status = ACCESS_DENIED
	decision.Reason = reason
}

func evaluateUserGroupGate(token AccessToken, descriptor SecurityDescriptor, desired AccessMask) GateResult {
	ownerInContext := descriptor.Owner.Valid() && sidInTokenIdentity(token, descriptor.Owner)
	matcher := func(ace ACE, allowACE bool) bool {
		if ace.SID.Equal(token.User) {
			return true
		}
		for _, group := range token.Groups {
			if !ace.SID.Equal(group.SID) {
				continue
			}
			if !allowACE {
				return true
			}
			if group.AllowsAllowACE() {
				return true
			}
		}
		return false
	}
	return evaluateDACL(desired, descriptor.DACL, ownerInContext, matcher)
}

func evaluatePackageCapabilityGate(token AccessToken, descriptor SecurityDescriptor, desired AccessMask) GateResult {
	packageSIDs := packagePrincipalSIDs(token)
	ownerInContext := descriptor.Owner.Valid() && containsSID(packageSIDs, descriptor.Owner)
	matcher := func(ace ACE, _ bool) bool {
		return containsSID(packageSIDs, ace.SID)
	}
	return evaluateDACL(desired, descriptor.DACL, ownerInContext, matcher)
}

func packagePrincipalSIDs(token AccessToken) []SID {
	candidates := make([]SID, 0, len(token.CapabilitySIDs)+4)
	add := func(sid SID) {
		if sid.Valid() && !containsSID(candidates, sid) {
			candidates = append(candidates, sid)
		}
	}

	add(token.PackageSID)
	if parent, ok := token.PackageSID.ParentPackageSID(); ok {
		add(parent)
	}
	for _, capability := range token.CapabilitySIDs {
		add(capability)
	}

	if token.IsLPAC {
		add(AllRestrictedApplicationPackagesSID)
		filtered := make([]SID, 0, len(candidates)+1)
		for _, candidate := range candidates {
			if !candidate.Equal(AllApplicationPackagesSID) {
				filtered = append(filtered, candidate)
			}
		}
		candidates = filtered
	} else {
		add(AllApplicationPackagesSID)
	}

	return candidates
}

func sidInTokenIdentity(token AccessToken, target SID) bool {
	if target.Equal(token.User) {
		return true
	}
	for _, group := range token.Groups {
		if target.Equal(group.SID) {
			return true
		}
	}
	return false
}

// evaluateDACL performs one ordered cumulative DACL pass. A nil DACL is a NULL
// DACL and grants the complete request. A non-nil empty DACL accumulates no ACEs.
func evaluateDACL(desired AccessMask, dacl *DACL, ownerInContext bool, matches func(ACE, bool) bool) GateResult {
	result := GateResult{}
	if dacl == nil {
		result.Pass = true
		result.Granted = desired
		return result
	}

	allowedMask := AccessMask(0)
	deniedMask := AccessMask(0)

	if ownerInContext {
		allowedMask |= desired & (ReadControl | WriteDAC)
	}

	for _, ace := range dacl.ACEs {
		allowACE := ace.Type == ACCESS_ALLOWED_ACE_TYPE
		if !matches(ace, allowACE) {
			continue
		}
		if allowACE {
			allowedMask |= ace.Mask
		} else {
			deniedMask |= ace.Mask
		}
	}

	result.Denied = desired & deniedMask
	result.Granted = desired & allowedMask &^ deniedMask
	result.Missing = desired &^ result.Granted
	result.Pass = result.Missing == 0
	return result
}
