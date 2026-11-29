package siptrans

import "strings"

// MagicCookie is the RFC 3261 magic cookie that MUST prefix the branch
// parameter of the top Via header field for a message to be considered
// part of an RFC 3261 transaction (Section 17.1.3 / 17.2.3).
const MagicCookie = "z9hG4bK"

// SIP methods relevant to the transaction layer.
const (
	MethodInvite   = "INVITE"
	MethodAck      = "ACK"
	MethodCancel   = "CANCEL"
	MethodBye      = "BYE"
	MethodOptions  = "OPTIONS"
	MethodRegister = "REGISTER"
)

// Via models the top Via header field of a SIP message. Only the
// transport, sent-by and branch components are relevant to transaction
// matching and retransmission behaviour.
type Via struct {
	Transport string // "UDP", "TCP", "TLS", ...
	SentBy    string // host or host:port of the sender
	Branch    string // branch parameter value (must carry the magic cookie)
}

// Reliable reports whether the Via transport is a reliable transport
// (TCP, TLS, SCTP, WS, WSS). UDP and anything unknown is treated as
// unreliable, per RFC 3261 Section 17 the retransmission timers only
// apply to unreliable transports.
func (v Via) Reliable() bool {
	switch strings.ToUpper(v.Transport) {
	case "TCP", "TLS", "SCTP", "WS", "WSS":
		return true
	default:
		return false
	}
}

// CSeq models the CSeq header field. The method component of CSeq (not
// the request-line method) is what RFC 3261 Section 17.1.3 uses for
// transaction matching; notably an ACK to a non-2xx response carries
// CSeq method "INVITE".
type CSeq struct {
	Number uint32
	Method string
}

// Message is a minimal SIP message as seen by the transaction layer.
type Message struct {
	IsRequest  bool
	Method     string // request-line method (requests only)
	StatusCode int    // response status code (responses only)
	Reason     string
	Via        Via // top Via only
	CSeq       CSeq
}

// NewRequest builds a request message carrying the magic cookie.
func NewRequest(method, sentBy, transport, branchSuffix string, cseq uint32) *Message {
	return &Message{
		IsRequest: true,
		Method:    strings.ToUpper(method),
		Via: Via{
			Transport: transport,
			SentBy:    sentBy,
			Branch:    MagicCookie + branchSuffix,
		},
		CSeq: CSeq{Number: cseq, Method: strings.ToUpper(method)},
	}
}

// NewResponse builds a response to req with the given status code,
// copying the top Via and CSeq as required for transaction matching.
func NewResponse(req *Message, code int, reason string) *Message {
	return &Message{
		StatusCode: code,
		Reason:     reason,
		Via:        req.Via,
		CSeq:       req.CSeq,
	}
}

// IsProvisional reports whether m is a 1xx response.
func (m *Message) IsProvisional() bool {
	return !m.IsRequest && m.StatusCode >= 100 && m.StatusCode < 200
}

// IsSuccess reports whether m is a 2xx response.
func (m *Message) IsSuccess() bool {
	return !m.IsRequest && m.StatusCode >= 200 && m.StatusCode < 300
}

// IsFinal reports whether m is a final (2xx-6xx) response.
func (m *Message) IsFinal() bool {
	return !m.IsRequest && m.StatusCode >= 200 && m.StatusCode < 700
}

// IsFailure reports whether m is a 3xx-6xx final response.
func (m *Message) IsFailure() bool {
	return !m.IsRequest && m.StatusCode >= 300 && m.StatusCode < 700
}

// BuildAck constructs the hop-by-hop ACK that the INVITE client
// transaction generates for a non-2xx final response (RFC 3261
// Section 17.1.1.3). The ACK reuses the INVITE's top Via branch and its
// CSeq, whose method remains INVITE.
func BuildAck(invite *Message) *Message {
	return &Message{
		IsRequest: true,
		Method:    MethodAck,
		Via:       invite.Via,
		CSeq:      CSeq{Number: invite.CSeq.Number, Method: MethodInvite},
	}
}
