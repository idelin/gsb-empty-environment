package dhcpv6

import (
	"errors"
	"fmt"
	"net/netip"
	"time"
)

type MessageType uint8

const (
	MessageSolicit            MessageType = 1
	MessageAdvertise          MessageType = 2
	MessageRequest            MessageType = 3
	MessageConfirm            MessageType = 4
	MessageRenew              MessageType = 5
	MessageRebind             MessageType = 6
	MessageReply              MessageType = 7
	MessageRelease            MessageType = 8
	MessageDecline            MessageType = 9
	MessageReconfigure        MessageType = 10
	MessageInformationRequest MessageType = 11
	MessageRelayForw          MessageType = 12
	MessageRelayRepl          MessageType = 13
)

func (m MessageType) String() string {
	switch m {
	case MessageSolicit:
		return "Solicit"
	case MessageAdvertise:
		return "Advertise"
	case MessageRequest:
		return "Request"
	case MessageConfirm:
		return "Confirm"
	case MessageRenew:
		return "Renew"
	case MessageRebind:
		return "Rebind"
	case MessageReply:
		return "Reply"
	case MessageRelease:
		return "Release"
	case MessageDecline:
		return "Decline"
	case MessageReconfigure:
		return "Reconfigure"
	case MessageInformationRequest:
		return "Information-Request"
	case MessageRelayForw:
		return "Relay-Forward"
	case MessageRelayRepl:
		return "Relay-Reply"
	default:
		return fmt.Sprintf("MessageType(%d)", uint8(m))
	}
}

type OptionCode uint16

const (
	OptionClientID        OptionCode = 1
	OptionServerID        OptionCode = 2
	OptionIANA            OptionCode = 3
	OptionIATA            OptionCode = 4
	OptionIAAddr          OptionCode = 5
	OptionORO             OptionCode = 6
	OptionPreference      OptionCode = 7
	OptionElapsedTime     OptionCode = 8
	OptionRelayMessage    OptionCode = 9
	OptionAuthentication  OptionCode = 11
	OptionServerUnicast   OptionCode = 12
	OptionStatusCode      OptionCode = 13
	OptionRapidCommit     OptionCode = 14
	OptionUserClass       OptionCode = 15
	OptionVendorClass     OptionCode = 16
	OptionVendorOptions   OptionCode = 17
	OptionInterfaceID     OptionCode = 18
	OptionReconfigureMsg  OptionCode = 19
	OptionReconfigureAcpt OptionCode = 20
	OptionIAPD            OptionCode = 25
	OptionIAPrefix        OptionCode = 26
	OptionFQDN            OptionCode = 39
)

func (c OptionCode) String() string {
	switch c {
	case OptionClientID:
		return "ClientID"
	case OptionServerID:
		return "ServerID"
	case OptionIANA:
		return "IA_NA"
	case OptionIATA:
		return "IA_TA"
	case OptionIAAddr:
		return "IAAddr"
	case OptionORO:
		return "ORO"
	case OptionPreference:
		return "Preference"
	case OptionElapsedTime:
		return "ElapsedTime"
	case OptionRelayMessage:
		return "RelayMessage"
	case OptionAuthentication:
		return "Authentication"
	case OptionServerUnicast:
		return "ServerUnicast"
	case OptionStatusCode:
		return "StatusCode"
	case OptionRapidCommit:
		return "RapidCommit"
	case OptionUserClass:
		return "UserClass"
	case OptionVendorClass:
		return "VendorClass"
	case OptionVendorOptions:
		return "VendorOptions"
	case OptionInterfaceID:
		return "InterfaceID"
	case OptionReconfigureMsg:
		return "ReconfigureMessage"
	case OptionReconfigureAcpt:
		return "ReconfigureAccept"
	case OptionIAPD:
		return "IA_PD"
	case OptionIAPrefix:
		return "IAPrefix"
	case OptionFQDN:
		return "FQDN"
	default:
		return fmt.Sprintf("OptionCode(%d)", uint16(c))
	}
}

type TransactionID uint32

const MaxTransactionID TransactionID = 0xffffff

func NewTransactionID(v uint32) TransactionID {
	return TransactionID(v & uint32(MaxTransactionID))
}

func (t TransactionID) Uint32() uint32 {
	return uint32(t)
}

type StatusCode uint16

const (
	StatusSuccess       StatusCode = 0
	StatusUnspecFail    StatusCode = 1
	StatusNoAddrsAvail  StatusCode = 2
	StatusNoBinding     StatusCode = 3
	StatusNotOnLink     StatusCode = 4
	StatusUseMulticast  StatusCode = 5
	StatusNoPrefixAvail StatusCode = 6
)

func (c StatusCode) String() string {
	switch c {
	case StatusSuccess:
		return "Success"
	case StatusUnspecFail:
		return "UnspecFail"
	case StatusNoAddrsAvail:
		return "NoAddrsAvail"
	case StatusNoBinding:
		return "NoBinding"
	case StatusNotOnLink:
		return "NotOnLink"
	case StatusUseMulticast:
		return "UseMulticast"
	case StatusNoPrefixAvail:
		return "NoPrefixAvail"
	default:
		return fmt.Sprintf("StatusCode(%d)", uint16(c))
	}
}

type Status struct {
	Code    StatusCode
	Message string
}

type IAType uint8

const (
	IATypeNA IAType = 1
	IATypePD IAType = 2
)

func (t IAType) String() string {
	switch t {
	case IATypeNA:
		return "IA_NA"
	case IATypePD:
		return "IA_PD"
	default:
		return fmt.Sprintf("IAType(%d)", uint8(t))
	}
}

type LeaseKey struct {
	DUID string
	IAID uint32
}

func NewLeaseKey(duid []byte, iaid uint32) LeaseKey {
	return LeaseKey{DUID: string(duid), IAID: iaid}
}

func (k LeaseKey) DUIDBytes() []byte {
	return []byte(k.DUID)
}

type Lease struct {
	Key               LeaseKey
	Kind              IAType
	Address           netip.Addr
	Prefix            netip.Prefix
	Pool              string
	PreferredLifetime uint32
	ValidLifetime     uint32
	T1                uint32
	T2                uint32
	BoundAt           time.Time
	UpdatedAt         time.Time
	ExpiresAt         time.Time
}

func (l Lease) Expired(now time.Time) bool {
	return !l.ExpiresAt.IsZero() && !now.Before(l.ExpiresAt)
}

type Binding struct {
	Key       LeaseKey
	Addresses []Lease
	Prefixes  []Lease
	UpdatedAt time.Time
}

var (
	ErrDrop                = errors.New("dhcpv6: message discarded")
	ErrInvalidMessage      = errors.New("dhcpv6: invalid message")
	ErrMissingClientID     = errors.New("dhcpv6: missing Client Identifier")
	ErrMissingServerID     = errors.New("dhcpv6: missing Server Identifier")
	ErrUnexpectedServerID  = errors.New("dhcpv6: unexpected Server Identifier")
	ErrServerIDMismatch    = errors.New("dhcpv6: Server Identifier mismatch")
	ErrInvalidLifetimes    = errors.New("dhcpv6: invalid lifetime relationship")
	ErrPoolExhausted       = errors.New("dhcpv6: resource pool exhausted")
	ErrOutsidePool         = errors.New("dhcpv6: resource outside pool")
	ErrAlreadyAllocated    = errors.New("dhcpv6: resource already allocated")
	ErrNotAllocated        = errors.New("dhcpv6: resource not allocated")
	ErrQuarantined         = errors.New("dhcpv6: resource quarantined")
	ErrOwnerMismatch       = errors.New("dhcpv6: resource owner mismatch")
	ErrUnsupportedMessage  = errors.New("dhcpv6: unsupported message type")
	ErrInvalidOption       = errors.New("dhcpv6: invalid option")
	ErrNoBinding           = errors.New("dhcpv6: no binding")
	ErrInvalidPrefixLength = errors.New("dhcpv6: invalid prefix length")
	ErrInvalidPrefix       = errors.New("dhcpv6: invalid prefix")
	ErrInvalidAddress      = errors.New("dhcpv6: invalid address")
	ErrInvalidPool         = errors.New("dhcpv6: invalid pool")
)

func ValidateLifetimes(preferred, valid, t1, t2 uint32) error {
	if preferred > valid {
		return fmt.Errorf("%w: preferred %d exceeds valid %d", ErrInvalidLifetimes, preferred, valid)
	}
	if t1 == 0 && t2 == 0 {
		return nil
	}
	if t1 >= t2 {
		return fmt.Errorf("%w: T1 %d must be less than T2 %d", ErrInvalidLifetimes, t1, t2)
	}
	if t2 > preferred {
		return fmt.Errorf("%w: T2 %d exceeds preferred lifetime %d", ErrInvalidLifetimes, t2, preferred)
	}
	return nil
}
