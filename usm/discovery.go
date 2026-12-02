package usm

import (
	"fmt"
	"strings"
)

// ReportInfo is a decoded SNMP Report PDU and its USM parameters.
type ReportInfo struct {
	Message   *Message
	RequestID int
	VarBinds  []VarBind
	ReportOID string
	Counter   uint64
	Security  SecurityParameters
}

// ParseReportMessage parses a plaintext Report message and extracts the first
// usmStats counter binding.
func ParseReportMessage(wire []byte) (*ReportInfo, error) {
	message, err := ParseMessage(wire)
	if err != nil {
		return nil, err
	}
	if message.Encrypted {
		return nil, fmt.Errorf("%w: report PDU is encrypted", ErrInvalidMessage)
	}
	_, _, reportPDU, err := ParseScopedPDU(message.PlainScopedPDU)
	if err != nil {
		return nil, err
	}
	requestID, bindings, err := ParseReportPDU(reportPDU)
	if err != nil {
		return nil, err
	}
	info := &ReportInfo{
		Message:   message,
		RequestID: requestID,
		VarBinds:  bindings,
		Security:  message.Security,
	}
	for _, binding := range bindings {
		if strings.HasPrefix(binding.OID, "1.3.6.1.6.3.15.1.1.") {
			info.ReportOID = binding.OID
			switch value := binding.Value.(type) {
			case Counter32:
				info.Counter = uint64(value)
			case uint32:
				info.Counter = uint64(value)
			case int64:
				info.Counter = uint64(value)
			}
			break
		}
	}
	return info, nil
}

// DiscoveryClient is the non-authoritative manager side of EngineID discovery
// and time synchronization.
type DiscoveryClient struct {
	Clock     Clock
	Sync      *NonAuthoritativeSync
	EngineID  []byte
	UserName  string
	AuthKey   []byte
	SyncLevel SecurityLevel
}

func NewDiscoveryClient(userName string, authKey []byte, clock Clock) *DiscoveryClient {
	if clock == nil {
		clock = NewManualClock(0)
	}
	return &DiscoveryClient{
		Clock:     clock,
		Sync:      NewNonAuthoritativeSync(nil, clock),
		UserName:  userName,
		AuthKey:   append([]byte(nil), authKey...),
		SyncLevel: LevelAuthNoPriv,
	}
}

// BuildEngineIDRequest creates the RFC 3414 section 4 discovery message:
// noAuthNoPriv, zero-length authoritative EngineID and zero-length user name.
func (c *DiscoveryClient) BuildEngineIDRequest(messageID int) ([]byte, error) {
	pdu, err := EncodeGetRequest(messageID, OIDSnmpEngineID)
	if err != nil {
		return nil, err
	}
	scopedPDU := EncodeScopedPDU(nil, nil, pdu)
	message := &Message{
		Version:        3,
		MessageID:      messageID,
		MaxSize:        65507,
		Flags:          Flags(LevelNoAuthNoPriv, true),
		SecurityModel:  USMSecurityModel,
		Security:       SecurityParameters{},
		PlainScopedPDU: scopedPDU,
	}
	return message.Marshal()
}

// LearnEngineID consumes the unknownEngineIDs discovery report and caches the
// authoritative EngineID and any timing carried by the report.
func (c *DiscoveryClient) LearnEngineID(wire []byte) (*ReportInfo, error) {
	info, err := ParseReportMessage(wire)
	if err != nil {
		return nil, err
	}
	if len(info.Security.AuthoritativeEngineID) == 0 {
		return nil, fmt.Errorf("%w: discovery report omitted EngineID", ErrInvalidSecurityParams)
	}
	c.EngineID = append([]byte(nil), info.Security.AuthoritativeEngineID...)
	c.Sync.SetEngineID(c.EngineID)
	c.Sync.ApplyReport(info.Security.Timing())
	return info, nil
}

// BuildTimeSyncRequest creates the authenticated synchronization probe with
// the discovered EngineID and boots/time set to zero.
func (c *DiscoveryClient) BuildTimeSyncRequest(messageID int) ([]byte, error) {
	if len(c.EngineID) == 0 {
		return nil, fmt.Errorf("%w: EngineID has not been discovered", ErrInvalidSecurityParams)
	}
	if len(c.AuthKey) == 0 {
		return nil, fmt.Errorf("%w: discovery client has no authentication key", ErrInvalidConfiguration)
	}
	pdu, err := EncodeGetRequest(messageID, OIDSnmpEngineID)
	if err != nil {
		return nil, err
	}
	scopedPDU := EncodeScopedPDU(c.EngineID, nil, pdu)
	message := &Message{
		Version:       3,
		MessageID:     messageID,
		MaxSize:       65507,
		Flags:         Flags(c.SyncLevel, true),
		SecurityModel: USMSecurityModel,
		Security: SecurityParameters{
			AuthoritativeEngineID:    c.EngineID,
			AuthoritativeEngineBoots: 0,
			AuthoritativeEngineTime:  0,
			UserName:                 c.UserName,
			AuthenticationParameters: make([]byte, AuthDigestSize),
		},
		PlainScopedPDU: scopedPDU,
	}
	return message.MarshalSigned(c.AuthKey)
}

// HandleTimeSyncReport verifies the signed NotInTimeWindows report, extracts
// its counter and applies the authoritative boots/time to the sync cache.
func (c *DiscoveryClient) HandleTimeSyncReport(wire []byte) (*ReportInfo, *Report, error) {
	info, err := ParseReportMessage(wire)
	if err != nil {
		return nil, nil, err
	}
	if len(c.AuthKey) > 0 {
		if err := VerifyWire(wire, c.AuthKey); err != nil {
			return info, nil, err
		}
	}
	violation := c.Sync.ApplyReport(info.Security.Timing())
	report := &Report{
		OID:      info.ReportOID,
		Counter:  info.Counter,
		EngineID: append([]byte(nil), info.Security.AuthoritativeEngineID...),
		Local:    c.Sync.Snapshot(),
		Received: info.Security.Timing(),
		Kind:     ReasonNotInTimeWindow,
	}
	if violation != nil {
		report.Kind = violation.Kind
	}
	return info, report, nil
}

// ReadyTiming returns the synchronized timing for the next request.
func (c *DiscoveryClient) ReadyTiming() Timing {
	return c.Sync.OutgoingTiming()
}
