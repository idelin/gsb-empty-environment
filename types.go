package kerberos

import (
	"errors"
	"fmt"
	"strings"
	"time"
	"unicode"
	"unicode/utf8"
)

// Kerberos application tag numbers used by the ticket-validation surface.
const (
	ApplicationTicket        = 1
	ApplicationEncTicketPart = 3
	ApplicationASReply       = 11
	ApplicationTGSReply      = 13
	ApplicationAPReq         = 14
	ApplicationEncASRepPart  = 25
	ApplicationEncTGSRepPart = 26
)

// KDC message types.
const (
	MessageTypeASReply  = 11
	MessageTypeTGSReply = 13
	MessageTypeAPReq    = 14
)

// PrincipalName name-type values commonly used by Kerberos.
const (
	NameTypeUnknown          int32 = 0
	NameTypePrincipal        int32 = 1
	NameTypeSRV              int32 = 2
	NameTypeSRVHostBased     int32 = 3
	NameTypeUID              int32 = 4
	NameTypeX500Principal    int32 = 5
	NameTypeSRVX500Principal int32 = 6
	NameTypeSRVX500HostBased int32 = 7
)

// Kerberos encryption type numbers that are valid in an EncryptedData etype
// field.  The PKINIT CMS OIDs (9 through 15) are deliberately not accepted
// here: RFC 4556 says they are not Kerberos encryption types and MUST NOT be
// used in an etype field.
const (
	ETypeDESCBCCRC           int32 = 1
	ETypeDESCBCMD4           int32 = 2
	ETypeDESCBCMD5           int32 = 3
	ETypeDES3CBCMD5          int32 = 5
	ETypeDES3CBCSHA1         int32 = 7
	ETypeDESHMACSHA1         int32 = 8
	ETypeDES3CBCSHA1KD       int32 = 16
	ETypeAES128CTSHMACSHA1   int32 = 17
	ETypeAES256CTSHMACSHA1   int32 = 18
	ETypeAES128CTSHMACSHA256 int32 = 19
	ETypeAES256CTSHMACSHA384 int32 = 20
	ETypeRC4HMACExp          int32 = 23
	ETypeRC4HMAC             int32 = 24
)

var knownETypes = map[int32]struct{}{
	ETypeDESCBCCRC:           {},
	ETypeDESCBCMD4:           {},
	ETypeDESCBCMD5:           {},
	ETypeDES3CBCMD5:          {},
	ETypeDES3CBCSHA1:         {},
	ETypeDESHMACSHA1:         {},
	ETypeDES3CBCSHA1KD:       {},
	ETypeAES128CTSHMACSHA1:   {},
	ETypeAES256CTSHMACSHA1:   {},
	ETypeAES128CTSHMACSHA256: {},
	ETypeAES256CTSHMACSHA384: {},
	ETypeRC4HMACExp:          {},
	ETypeRC4HMAC:             {},
}

// TicketFlags is the 32-bit Kerberos TicketFlags BIT STRING.  Bit zero is the
// most significant bit of the word.
type TicketFlags uint32

// Ticket flag bit positions from RFC 4120 section 5.2.8.
const (
	FlagReserved               = 0
	FlagForwardable            = 1
	FlagForwarded              = 2
	FlagProxiable              = 3
	FlagProxy                  = 4
	FlagAllowPostdate          = 5
	FlagPostdated              = 6
	FlagInvalid                = 7
	FlagRenewable              = 8
	FlagInitial                = 9
	FlagPreAuthent             = 10
	FlagHWAuthent              = 11
	FlagTransitedPolicyChecked = 12
	FlagOKAsDelegate           = 13
)

// Has reports whether bit is set in f.
func (f TicketFlags) Has(bit int) bool {
	if bit < 0 || bit > 31 {
		return false
	}
	return uint32(f)&(uint32(1)<<uint(31-bit)) != 0
}

// With returns f with bit set to on.
func (f TicketFlags) With(bit int, on bool) TicketFlags {
	if bit < 0 || bit > 31 {
		return f
	}
	mask := uint32(1) << uint(31-bit)
	if on {
		return TicketFlags(uint32(f) | mask)
	}
	return TicketFlags(uint32(f) &^ mask)
}

// PrincipalName is RFC 4120 PrincipalName.
type PrincipalName struct {
	NameType   int32
	NameString []string
}

// String joins the components with '/' in the conventional Kerberos form.
func (p PrincipalName) String() string {
	return strings.Join(p.NameString, "/")
}

// FullName includes the realm when realm is non-empty.
func (p PrincipalName) FullName(realm string) string {
	if realm == "" {
		return p.String()
	}
	return p.String() + "@" + realm
}

func (p PrincipalName) validate(what string) error {
	if p.NameType < 0 {
		return fmt.Errorf("%w: %s name-type must not be negative", ErrInvalidPrincipal, what)
	}
	if len(p.NameString) == 0 {
		return fmt.Errorf("%w: %s has no name components", ErrInvalidPrincipal, what)
	}
	for i, component := range p.NameString {
		if err := validateKerberosString(component); err != nil {
			return fmt.Errorf("%w: %s component %d: %v", ErrInvalidPrincipal, what, i, err)
		}
	}
	return nil
}

func validateKerberosString(s string) error {
	if s == "" {
		return fmt.Errorf("%w: empty string", ErrInvalidString)
	}
	if !utf8.ValidString(s) {
		return fmt.Errorf("%w: invalid UTF-8", ErrInvalidString)
	}
	for _, r := range s {
		if unicode.IsControl(r) || unicode.Is(unicode.Cf, r) {
			return fmt.Errorf("%w: control character U+%04X", ErrInvalidString, r)
		}
	}
	return nil
}

// EncryptionKey is RFC 4120 EncryptionKey.
type EncryptionKey struct {
	KeyType  int32
	KeyValue []byte
}

// EncryptedData is RFC 4120 EncryptedData.
type EncryptedData struct {
	EType   int32
	KVNO    uint32
	HasKVNO bool
	Cipher  []byte
}

// Ticket is the RFC 4120 Ticket ([APPLICATION 1]).
type Ticket struct {
	TktVNO  int32
	Realm   string
	SName   PrincipalName
	EncPart EncryptedData
	Raw     []byte
}

// TransitedEncoding is RFC 4120 TransitedEncoding.
type TransitedEncoding struct {
	TrType   int32
	Contents []byte
}

// HostAddress is RFC 4120 HostAddress.
type HostAddress struct {
	AddrType int32
	Address  []byte
}

// AuthorizationDataEntry is one element of RFC 4120 AuthorizationData.
type AuthorizationDataEntry struct {
	ADType int32
	ADData []byte
}

// Common authorization-data type numbers.
const (
	ADIfRelevant int32 = 1
	ADWin2KPAC   int32 = 128
)

// EncTicketPart is the decrypted RFC 4120 EncTicketPart ([APPLICATION 3]).
type EncTicketPart struct {
	Flags             TicketFlags
	Key               EncryptionKey
	CRealm            string
	CName             PrincipalName
	Transited         TransitedEncoding
	AuthTime          time.Time
	StartTime         *time.Time
	EndTime           time.Time
	RenewTill         *time.Time
	CAddr             []HostAddress
	AuthorizationData []AuthorizationDataEntry
	Raw               []byte
}

// EffectiveStartTime returns starttime, falling back to authtime.
func (t *EncTicketPart) EffectiveStartTime() time.Time {
	if t == nil {
		return time.Time{}
	}
	if t.StartTime != nil {
		return *t.StartTime
	}
	return t.AuthTime
}

// KDCReply is the common AS-REP/TGS-REP structure (RFC 4120 KDC-REP).
type KDCReply struct {
	Pvno    int32
	MsgType int32
	PAData  []PAData
	CRealm  string
	CName   PrincipalName
	Ticket  Ticket
	EncPart EncryptedData
	Raw     []byte
}

// ASRep and ASReply are aliases for KDCReply returned by ParseASREP.
type ASRep = KDCReply

// ASReply is an alias for KDCReply.
type ASReply = KDCReply

// TGSRep and TGSReply are aliases for KDCReply returned by ParseTGSREP.
type TGSRep = KDCReply

// TGSReply is an alias for KDCReply.
type TGSReply = KDCReply

// PAData is RFC 4120 PA-DATA.
type PAData struct {
	PADataType  int32
	PADataValue []byte
}

// APReq is RFC 4120 AP-REQ ([APPLICATION 14]).
type APReq struct {
	Pvno          int32
	MsgType       int32
	APOptions     TicketFlags
	Ticket        Ticket
	Authenticator EncryptedData
	Raw           []byte
}

// LastReqEntry is one element of RFC 4120 LastReq.
type LastReqEntry struct {
	LRType  int32
	LRValue time.Time
}

// EncKDCRepPart is the decrypted encrypted part of a KDC reply.  It is used
// for nonce replay checks and is exposed separately because the package does
// not own the caller's long-term or session keys.
type EncKDCRepPart struct {
	Application     int
	Flags           TicketFlags
	Key             EncryptionKey
	LastReq         []LastReqEntry
	Nonce           uint32
	KeyExpiration   *time.Time
	AuthTime        time.Time
	StartTime       *time.Time
	EndTime         time.Time
	RenewTill       *time.Time
	SRealm          string
	SName           PrincipalName
	CAddr           []HostAddress
	EncryptedPAData []PAData
	Raw             []byte
}

// EffectiveStartTime returns starttime, falling back to authtime.
func (p *EncKDCRepPart) EffectiveStartTime() time.Time {
	if p == nil {
		return time.Time{}
	}
	if p.StartTime != nil {
		return *p.StartTime
	}
	return p.AuthTime
}

var (
	// ErrInvalidMessage identifies malformed or unexpected Kerberos messages.
	ErrInvalidMessage = errors.New("kerberos: invalid message")
	// ErrInvalidTicket identifies ticket-structure policy failures.
	ErrInvalidTicket = errors.New("kerberos: invalid ticket")
	// ErrInvalidPrincipal identifies invalid principal names or realms.
	ErrInvalidPrincipal = errors.New("kerberos: invalid principal")
	// ErrInvalidString identifies empty or control-containing Kerberos strings.
	ErrInvalidString = errors.New("kerberos: invalid Kerberos string")
	// ErrInvalidEType identifies an unknown or forbidden encryption type.
	ErrInvalidEType = errors.New("kerberos: invalid etype")
	// ErrTicketTime identifies ticket time-window or renewal failures.
	ErrTicketTime = errors.New("kerberos: ticket time validation failed")
	// ErrNonceMismatch identifies a replayed or mismatched KDC response.
	ErrNonceMismatch = errors.New("kerberos: nonce mismatch")
)
