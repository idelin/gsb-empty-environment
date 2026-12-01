// Package dnsmsg implements strict RFC 1035 DNS wire-protocol parsing and
// serialization with message compression support.
//
// The package has no dependencies outside the Go standard library. Domain
// names are stored as plain text labels without a trailing dot (the root
// zone is represented by "."). Original letter casing is always preserved;
// name comparisons are case-insensitive.
package dnsmsg

import "errors"

// Wire-protocol errors. All parse failures return one of these sentinels,
// possibly wrapped, so callers can detect malformed or hostile messages.
var (
	ErrShortMessage      = errors.New("dnsmsg: message shorter than 12 octets")
	ErrTruncated         = errors.New("dnsmsg: truncated message")
	ErrLabelTooLong      = errors.New("dnsmsg: label exceeds 63 octets")
	ErrNameTooLong       = errors.New("dnsmsg: encoded name exceeds 255 octets")
	ErrInvalidName       = errors.New("dnsmsg: invalid domain name")
	ErrReservedLabelType = errors.New("dnsmsg: reserved label type (bits 01 or 10)")
	ErrForwardPointer    = errors.New("dnsmsg: compression pointer does not point backwards")
	ErrPointerLoop       = errors.New("dnsmsg: compression pointer loop detected")
	ErrPointerOutOfRange = errors.New("dnsmsg: compression pointer out of range")
	ErrTooManyPointers   = errors.New("dnsmsg: too many compression pointers")
	ErrRDataLength       = errors.New("dnsmsg: rdata length mismatch")
	ErrBadAddressLength  = errors.New("dnsmsg: address rdata has wrong length")
	ErrSectionCount      = errors.New("dnsmsg: section count mismatch")
	ErrMessageTooLarge   = errors.New("dnsmsg: serialized message exceeds 65535 octets")
)

// Type is a DNS resource record TYPE.
type Type uint16

// Common RFC 1035 / 3596 record types.
const (
	TypeA     Type = 1
	TypeNS    Type = 2
	TypeCNAME Type = 5
	TypeSOA   Type = 6
	TypePTR   Type = 12
	TypeMX    Type = 15
	TypeTXT   Type = 16
	TypeAAAA  Type = 28
	TypeSRV   Type = 33
	TypeOPT   Type = 41
	TypeANY   Type = 255
)

// Class is a DNS resource record CLASS.
type Class uint16

// Standard DNS classes.
const (
	ClassIN  Class = 1
	ClassCS  Class = 2
	ClassCH  Class = 3
	ClassHS  Class = 4
	ClassANY Class = 255
)

// Header response codes.
const (
	RCodeOK       uint8 = 0
	RCodeFormErr  uint8 = 1
	RCodeServFail uint8 = 2
	RCodeNXDomain uint8 = 3
	RCodeNotImp   uint8 = 4
	RCodeRefused  uint8 = 5
)

// Header models the 12-octet DNS message header.
type Header struct {
	ID                 uint16
	Response           bool
	Opcode             uint8
	Authoritative      bool
	Truncated          bool
	RecursionDesired   bool
	RecursionAvailable bool
	Zero               bool
	AuthenticatedData  bool
	CheckingDisabled   bool
	RCode              uint8
}

// Question is one entry of the question section.
type Question struct {
	Name  string
	Type  Type
	Class Class
}

// RData is the type-specific payload of a resource record.
type RData interface {
	pack(w *wireWriter) error
	// String returns a human-readable representation of the rdata.
	String() string
}

// Record is one resource record.
type Record struct {
	Name  string
	Type  Type
	Class Class
	TTL   uint32
	Data  RData
}

// Message is a complete DNS message.
type Message struct {
	Header
	Question   []Question
	Answer     []Record
	Authority  []Record
	Additional []Record
}

// A is an IPv4 address record.
type A struct {
	IP [4]byte
}

// AAAA is an IPv6 address record.
type AAAA struct {
	IP [16]byte
}

// CNAME points at a canonical name.
type CNAME struct {
	Target string
}

// NS names an authoritative nameserver.
type NS struct {
	Target string
}

// PTR is a pointer record.
type PTR struct {
	Target string
}

// SOA marks a zone apex.
type SOA struct {
	NS      string
	Mbox    string
	Serial  uint32
	Refresh uint32
	Retry   uint32
	Expire  uint32
	Minimum uint32
}

// MX is a mail exchange record.
type MX struct {
	Priority uint16
	Target   string
}

// TXT holds the original length-prefixed character strings.
type TXT struct {
	Values [][]byte
}

// SRV is a service locator record.
type SRV struct {
	Priority uint16
	Weight   uint16
	Port     uint16
	Target   string
}

// Raw preserves rdata of types this package does not model explicitly.
// The bytes are copied verbatim and re-emitted without compression.
type Raw struct {
	Bytes []byte
}
