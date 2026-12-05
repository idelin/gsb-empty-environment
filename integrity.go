package accesscheck

import "strings"

// IntegrityLevel is one of the mandatory integrity levels modeled by the host.
type IntegrityLevel string

const (
	IntegrityUntrusted IntegrityLevel = "Untrusted"
	IntegrityLow       IntegrityLevel = "Low"
	IntegrityMedium    IntegrityLevel = "Medium"
	IntegrityHigh      IntegrityLevel = "High"
)

// ParseIntegrityLevel parses the four supported level names. The canonical
// constants use the exact Windows display names requested by the model.
func ParseIntegrityLevel(value string) (IntegrityLevel, bool) {
	switch IntegrityLevel(strings.TrimSpace(value)) {
	case IntegrityUntrusted, IntegrityLow, IntegrityMedium, IntegrityHigh:
		return IntegrityLevel(strings.TrimSpace(value)), true
	}

	switch strings.ToLower(strings.TrimSpace(value)) {
	case "untrusted":
		return IntegrityUntrusted, true
	case "low":
		return IntegrityLow, true
	case "medium":
		return IntegrityMedium, true
	case "high":
		return IntegrityHigh, true
	default:
		return "", false
	}
}

func (level IntegrityLevel) rank() (int, bool) {
	switch strings.ToLower(strings.TrimSpace(string(level))) {
	case "untrusted":
		return 0, true
	case "low":
		return 1, true
	case "medium":
		return 2, true
	case "high":
		return 3, true
	default:
		return 0, false
	}
}

// IntegrityLevelFromSID maps an S-1-16-<RID> label SID to its modeled level.
func IntegrityLevelFromSID(sid SID) (IntegrityLevel, bool) {
	if !sid.IsMandatoryIntegritySID() {
		return "", false
	}
	switch sid.SubAuthorities[0] {
	case 0x00000000:
		return IntegrityUntrusted, true
	case 0x00001000:
		return IntegrityLow, true
	case 0x00002000:
		return IntegrityMedium, true
	case 0x00003000:
		return IntegrityHigh, true
	default:
		return "", false
	}
}

const (
	integrityWriteUpBits = FileWriteData | FileAppendData | FileWriteEA |
		FileWriteAttributes | RegistrySetValue | RegistryCreateSubKey |
		RegistryCreateLink | Delete | WriteDAC | WriteOwner | AccessSystemSecurity

	integrityReadUpBits = FileReadData | FileReadEA | FileReadAttributes |
		RegistryQueryValue | RegistryEnumerateSubKeys | RegistryNotify |
		ReadControl | AccessSystemSecurity

	integrityExecuteUpBits = FileExecute
)

// mandatoryIntegrityBlock returns the requested bits that MIC must block because
// the token level is below the object label and the corresponding policy is set.
func mandatoryIntegrityBlock(token AccessToken, descriptor SecurityDescriptor, desired AccessMask) (AccessMask, bool) {
	label := descriptor.IntegrityLabel
	if label == nil {
		return 0, true
	}

	tokenRank, tokenOK := token.IntegrityLevel.rank()
	if !tokenOK {
		return 0, false
	}
	labelRank, labelOK := label.Level.rank()
	if !labelOK {
		return 0, false
	}
	if tokenRank >= labelRank {
		return 0, true
	}

	var constrained AccessMask
	if label.Policy&MandatoryNoWriteUp != 0 {
		constrained |= integrityWriteUpBits | GenericWrite | GenericAll
	}
	if label.Policy&MandatoryNoReadUp != 0 {
		constrained |= integrityReadUpBits | GenericRead | GenericAll
	}
	if label.Policy&MandatoryNoExecuteUp != 0 {
		constrained |= integrityExecuteUpBits | GenericExecute | GenericAll
	}

	return desired & constrained, true
}
