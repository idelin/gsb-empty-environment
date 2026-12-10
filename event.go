package syslog

import "time"

// Message is one decoded RFC 5424 syslog event.
type Message struct {
	// FrameOffset is the absolute offset of the first framing byte: the
	// first octet-count digit or the '<' of a non-transparent frame.
	FrameOffset int64

	// MessageOffset is the absolute offset of the RFC 5424 message start.
	MessageOffset int64

	// EndOffset is the exclusive absolute offset after the complete frame.
	EndOffset int64

	Priority int
	Facility int
	Severity int
	Version  int

	// Timestamp preserves the original RFC 5424 timestamp token. The NIL
	// value is represented as "-"; Time is zero and HasTimestamp is false.
	Timestamp    string
	Time         time.Time
	HasTimestamp bool

	Hostname string
	AppName  string
	ProcID   string
	MsgID    string

	// StructuredData maps SD-ID to parameter name/value dictionaries.
	StructuredData map[string]map[string]string

	// Message is the raw MSG octets after the structured-data separator.
	// An RFC 5424 UTF-8 BOM at the start of MSG is preserved as part of
	// the message body; a BOM at a stream/frame boundary is framing prefix
	// and is skipped by StreamDecoder.
	Message string
}

// Event is an alias for Message, matching the streaming event terminology.
type Event = Message

const (
	SeverityEmergency     = 0
	SeverityAlert         = 1
	SeverityCritical      = 2
	SeverityError         = 3
	SeverityWarning       = 4
	SeverityNotice        = 5
	SeverityInformational = 6
	SeverityDebug         = 7
)

var severityNames = [...]string{
	"emergency", "alert", "critical", "error", "warning", "notice", "info", "debug",
}

var facilityNames = [...]string{
	"kern", "user", "mail", "daemon", "auth", "syslog", "lpr", "news",
	"uucp", "cron", "authpriv", "ftp", "ntp", "audit", "alert", "clock",
	"local0", "local1", "local2", "local3", "local4", "local5", "local6", "local7",
}

// SeverityName returns the RFC 5424 severity name.
func (m *Message) SeverityName() string {
	if m == nil || m.Severity < 0 || m.Severity >= len(severityNames) {
		return "unknown"
	}
	return severityNames[m.Severity]
}

// FacilityName returns the RFC 5424 facility name.
func (m *Message) FacilityName() string {
	if m == nil || m.Facility < 0 || m.Facility >= len(facilityNames) {
		return "unknown"
	}
	return facilityNames[m.Facility]
}

// SD returns the parameter dictionary for id, or nil when absent.
func (m *Message) SD(id string) map[string]string {
	if m == nil {
		return nil
	}
	return m.StructuredData[id]
}
