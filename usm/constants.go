package usm

import "errors"

const (
	// TimeWindowSeconds is the fixed RFC 3414 USM timeliness window.
	TimeWindowSeconds uint32 = 150

	// MaxEngineBoots is the Counter32 latch value from RFC 3414 section 3.2.
	MaxEngineBoots uint32 = 2147483647

	// USMSecurityModel is the SNMPv3 User-Based Security Model identifier.
	USMSecurityModel = 3

	// PasswordExpansionOctets is the RFC 3414 Appendix A repetition length.
	PasswordExpansionOctets = 1 << 20

	// AuthDigestSize is the full HMAC-SHA-256 digest size used by this profile.
	AuthDigestSize = 32

	// FlagAuth marks msgFlags bit 0.
	FlagAuth byte = 0x01
	// FlagPriv marks msgFlags bit 1.
	FlagPriv byte = 0x02
	// FlagReportable marks msgFlags bit 2.
	FlagReportable byte = 0x04
)

// USM statistics OIDs from SNMP-USER-BASED-SM-MIB.
const (
	OIDUsmStatsUnsupportedSecLevels = "1.3.6.1.6.3.15.1.1.1"
	OIDUsmStatsNotInTimeWindows     = "1.3.6.1.6.3.15.1.1.2"
	OIDUsmStatsUnknownUserNames     = "1.3.6.1.6.3.15.1.1.3"
	OIDUsmStatsUnknownEngineIDs     = "1.3.6.1.6.3.15.1.1.4"
	OIDUsmStatsWrongDigests         = "1.3.6.1.6.3.15.1.1.5"
	OIDUsmStatsDecryptionErrors     = "1.3.6.1.6.3.15.1.1.6"

	// OIDSnmpEngineID is the scalar queried by the first discovery request.
	OIDSnmpEngineID = "1.3.6.1.6.3.10.2.1.1.0"
)

// Reason values identify why a USM message was not accepted.
const (
	ReasonUnknownEngineID      = "usmStatsUnknownEngineIDs"
	ReasonUnknownUserName      = "usmStatsUnknownUserNames"
	ReasonUnsupportedLevel     = "usmStatsUnsupportedSecLevels"
	ReasonWrongDigest          = "usmStatsWrongDigests"
	ReasonDecryptionError      = "usmStatsDecryptionErrors"
	ReasonNotInTimeWindow      = "usmStatsNotInTimeWindows"
	ReasonReplay               = "replay_detected"
	ReasonInvalidMessage       = "invalid_message"
	ReasonInvalidConfiguration = "invalid_configuration"
)

// Sentinel errors for callers that want programmatic handling.
var (
	ErrInvalidBER            = errors.New("usm: invalid BER encoding")
	ErrInvalidMessage        = errors.New("usm: invalid SNMP message")
	ErrInvalidConfiguration  = errors.New("usm: invalid USM configuration")
	ErrInvalidSecurityParams = errors.New("usm: invalid USM security parameters")
	ErrAuthDigestMismatch    = errors.New("usm: HMAC-SHA-256 authentication digest mismatch")
	ErrAuthParameterLength   = errors.New("usm: authentication parameter must be 32 octets")
	ErrPrivacyParameter      = errors.New("usm: invalid privacy parameters")
	ErrReplay                = errors.New("usm: replayed authenticated message")
	ErrBootsLatched          = errors.New("usm: engine boots counter is latched at 2147483647")
	ErrPrivacyWithoutAuth    = errors.New("usm: privacy requires authentication")
)
