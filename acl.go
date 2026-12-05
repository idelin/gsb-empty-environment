package accesscheck

// AccessMask is the Windows ACCESS_MASK bit layout. The package also uses the
// semantic file/registry-style specific bits below for mandatory-label mapping.
type AccessMask uint32

const (
	Delete               AccessMask = 0x00010000
	ReadControl          AccessMask = 0x00020000
	WriteDAC             AccessMask = 0x00040000
	WriteOwner           AccessMask = 0x00080000
	Synchronize          AccessMask = 0x00100000
	AccessSystemSecurity AccessMask = 0x01000000
	MaximumAllowed       AccessMask = 0x02000000
	GenericRead          AccessMask = 0x80000000
	GenericWrite         AccessMask = 0x40000000
	GenericExecute       AccessMask = 0x20000000
	GenericAll           AccessMask = 0x10000000
)

const (
	FileReadData        AccessMask = 0x00000001
	FileWriteData       AccessMask = 0x00000002
	FileAppendData      AccessMask = 0x00000004
	FileReadEA          AccessMask = 0x00000008
	FileWriteEA         AccessMask = 0x00000010
	FileExecute         AccessMask = 0x00000020
	FileDeleteChild     AccessMask = 0x00000040
	FileReadAttributes  AccessMask = 0x00000080
	FileWriteAttributes AccessMask = 0x00000100
)

const (
	RegistryQueryValue       AccessMask = 0x00000001
	RegistrySetValue         AccessMask = 0x00000002
	RegistryCreateSubKey     AccessMask = 0x00000004
	RegistryEnumerateSubKeys AccessMask = 0x00000008
	RegistryNotify           AccessMask = 0x00000010
	RegistryCreateLink       AccessMask = 0x00000020
)

// ACEType identifies the two DACL ACE classes modeled by this package.
type ACEType uint8

const (
	ACCESS_ALLOWED_ACE_TYPE ACEType = 0
	ACCESS_DENIED_ACE_TYPE  ACEType = 1
)

const (
	ACEAllowed = ACCESS_ALLOWED_ACE_TYPE
	ACEDenied  = ACCESS_DENIED_ACE_TYPE
)

// ACE is one ordered entry in a DACL.
type ACE struct {
	Type ACEType
	SID  SID
	Mask AccessMask
}

// AllowACE constructs an ACCESS_ALLOWED_ACE.
func AllowACE(sid SID, mask AccessMask) ACE {
	return ACE{Type: ACCESS_ALLOWED_ACE_TYPE, SID: sid, Mask: mask}
}

// DenyACE constructs an ACCESS_DENIED_ACE.
func DenyACE(sid SID, mask AccessMask) ACE {
	return ACE{Type: ACCESS_DENIED_ACE_TYPE, SID: sid, Mask: mask}
}

// DACL is an ordered discretionary access control list. A nil *DACL represents
// a NULL DACL and grants all access. A non-nil DACL with an empty ACE slice is
// an empty DACL and grants no discretionary access except the narrow owner rights.
type DACL struct {
	ACEs []ACE
}

// NewDACL creates an ordered DACL from ACE fixtures.
func NewDACL(aces ...ACE) *DACL {
	return &DACL{ACEs: aces}
}

// GroupAttributes are the Windows token group attribute flags used by AccessCheck.
type GroupAttributes uint32

const (
	SE_GROUP_MANDATORY          GroupAttributes = 0x00000001
	SE_GROUP_ENABLED_BY_DEFAULT GroupAttributes = 0x00000002
	SE_GROUP_ENABLED            GroupAttributes = 0x00000004
	SE_GROUP_OWNER              GroupAttributes = 0x00000008
	SE_GROUP_USE_FOR_DENY_ONLY  GroupAttributes = 0x00000010
	SE_GROUP_INTEGRITY          GroupAttributes = 0x00000020
)

// Group is a token group SID with its Windows attribute flags.
type Group struct {
	SID        SID
	Attributes GroupAttributes
}

// Enabled reports SE_GROUP_ENABLED.
func (group Group) Enabled() bool {
	return group.Attributes&SE_GROUP_ENABLED != 0
}

// DenyOnly reports SE_GROUP_USE_FOR_DENY_ONLY.
func (group Group) DenyOnly() bool {
	return group.Attributes&SE_GROUP_USE_FOR_DENY_ONLY != 0
}

// AllowsAllowACE reports whether the group may satisfy an allow ACE. A deny-only
// group and a disabled group are skipped for allow evaluation.
func (group Group) AllowsAllowACE() bool {
	return group.Enabled() && !group.DenyOnly()
}

// AccessToken is the simulated Windows authorization context.
type AccessToken struct {
	User           SID
	Groups         []Group
	IntegrityLevel IntegrityLevel
	IsAppContainer bool
	IsLPAC         bool
	PackageSID     SID
	CapabilitySIDs []SID
}

// MandatoryPolicy contains the SACL mandatory-label policy bits.
type MandatoryPolicy uint32

const (
	MandatoryNoWriteUp   MandatoryPolicy = 0x00000001
	MandatoryNoReadUp    MandatoryPolicy = 0x00000002
	MandatoryNoExecuteUp MandatoryPolicy = 0x00000004
)

// MandatoryLabel is the object's SACL integrity label and its up-access policy.
type MandatoryLabel struct {
	Level  IntegrityLevel
	Policy MandatoryPolicy
}

// SecurityDescriptor contains the owner, mandatory integrity label, and DACL.
type SecurityDescriptor struct {
	Owner          SID
	IntegrityLabel *MandatoryLabel
	DACL           *DACL
}
