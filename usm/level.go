package usm

import "fmt"

// SecurityLevel is the USM security level requested by a message.
type SecurityLevel uint8

const (
	LevelNoAuthNoPriv SecurityLevel = 0
	LevelAuthNoPriv   SecurityLevel = 1
	LevelAuthPriv     SecurityLevel = 2
)

// Authenticated reports whether authentication is required.
func (l SecurityLevel) Authenticated() bool {
	return l == LevelAuthNoPriv || l == LevelAuthPriv
}

// Private reports whether privacy is required.
func (l SecurityLevel) Private() bool {
	return l == LevelAuthPriv
}

// String returns the SNMP security-level name.
func (l SecurityLevel) String() string {
	switch l {
	case LevelNoAuthNoPriv:
		return "noAuthNoPriv"
	case LevelAuthNoPriv:
		return "authNoPriv"
	case LevelAuthPriv:
		return "authPriv"
	default:
		return fmt.Sprintf("unknown(%d)", uint8(l))
	}
}

// Flags encodes a security level and reportable bit into msgFlags.
func Flags(level SecurityLevel, reportable bool) byte {
	var flags byte
	if level.Authenticated() {
		flags |= FlagAuth
	}
	if level.Private() {
		flags |= FlagPriv
	}
	if reportable {
		flags |= FlagReportable
	}
	return flags
}

// LevelFromFlags decodes and validates msgFlags.
func LevelFromFlags(flags byte) (SecurityLevel, error) {
	authenticated := flags&FlagAuth != 0
	private := flags&FlagPriv != 0
	switch {
	case private && !authenticated:
		return LevelNoAuthNoPriv, ErrPrivacyWithoutAuth
	case private && authenticated:
		return LevelAuthPriv, nil
	case authenticated && !private:
		return LevelAuthNoPriv, nil
	default:
		return LevelNoAuthNoPriv, nil
	}
}

func levelAllowed(configured, requested SecurityLevel) bool {
	return configured >= requested
}
