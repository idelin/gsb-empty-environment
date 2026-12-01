package wgverify

import (
	"errors"
	"fmt"
	"sync/atomic"
	"time"
)

// Action describes what the data-plane service should do with a verified frame.
type Action int

const (
	// ActionAccept means the frame passed every applicable check.
	ActionAccept Action = iota
	// ActionDrop means the frame must be silently discarded with no reply
	// (malformed frame or invalid MAC1). This blocks scanning and expensive
	// handshake work.
	ActionDrop
	// ActionCookieChallenge means MAC1 was valid but Under Load enforcement
	// requires a valid MAC2; the service should send the returned Type 3
	// Cookie Reply and drop the current frame.
	ActionCookieChallenge
	// ActionReject means the frame failed a replay/state check.
	ActionReject
)

// String returns a stable action name for logging/metrics.
func (a Action) String() string {
	switch a {
	case ActionAccept:
		return "accept"
	case ActionDrop:
		return "drop"
	case ActionCookieChallenge:
		return "cookie_challenge"
	case ActionReject:
		return "reject"
	default:
		return "unknown"
	}
}

// ErrMAC2Required is returned (wrapped in HandshakeResult.Err) when a frame
// under load lacks a valid MAC2.
var ErrMAC2Required = errors.New("wgverify: under load requires valid MAC2 cookie")

// HandshakeResult is the outcome of CheckHandshake.
type HandshakeResult struct {
	Action Action
	// Err carries the underlying rejection cause (nil on ActionAccept).
	Err error
	// Packet is the parsed frame when parsing succeeded.
	Packet *Packet
	// TAI is the decoded initiation timestamp (Type 1 only).
	TAI TAI64N
	// CookieReply is the ready-to-send 64-byte Type 3 challenge when
	// Action == ActionCookieChallenge.
	CookieReply []byte
}

// Gateway is the importable verification facade for a data-plane WireGuard
// gateway. It owns the per-peer TAI64N replay state and the rotating cookie
// authority, plus the global Under Load switch.
type Gateway struct {
	timestamps *TimestampTracker
	cookies    *CookieAuthority
	underLoad  atomic.Bool
}

// NewGateway builds a Gateway with a random cookie salt and the real clock.
func NewGateway() *Gateway {
	return &Gateway{
		timestamps: NewTimestampTracker(),
		cookies:    NewCookieAuthority(),
	}
}

// NewGatewayWithAuthority builds a Gateway using a caller-provided cookie
// authority (e.g. a deterministic clock for tests or a shared salt service).
func NewGatewayWithAuthority(authority *CookieAuthority) *Gateway {
	if authority == nil {
		authority = NewCookieAuthority()
	}
	return &Gateway{
		timestamps: NewTimestampTracker(),
		cookies:    authority,
	}
}

// SetUnderLoad toggles the simulated/real Under Load state. When true, valid
// MAC2 is mandatory for Type 1/2 handshakes.
func (g *Gateway) SetUnderLoad(load bool) { g.underLoad.Store(load) }

// UnderLoad reports the current load state.
func (g *Gateway) UnderLoad() bool { return g.underLoad.Load() }

// Timestamps exposes the handshake TAI64N tracker (for inspection/reset).
func (g *Gateway) Timestamps() *TimestampTracker { return g.timestamps }

// CookieAuthority exposes the cookie/MAC2 authority.
func (g *Gateway) CookieAuthority() *CookieAuthority { return g.cookies }

// CheckHandshake verifies a raw Type 1 Handshake Initiation or Type 2
// Handshake Response UDP payload.
//
// peerID keys the per-peer TAI64N monotonic state (use the configured peer
// identity or the mapped endpoint id). staticPub is the 32-byte static public
// key used in the MAC1 derivation. source is the observed UDP source
// endpoint used for the cookie/MAC2 check. now is the verification time
// (inject a clock in tests).
//
// Ordering is deliberate: strict parsing and MAC1 run first so unauthenticated
// probers are dropped before any state or expensive work; MAC2 is enforced
// only while Under Load; the TAI64N monotonic check then blocks replays.
func (g *Gateway) CheckHandshake(raw []byte, peerID string, staticPub []byte, source SourceEndpoint, now time.Time) HandshakeResult {
	pkt, err := ParseFrame(raw)
	if err != nil {
		return HandshakeResult{Action: ActionDrop, Err: err}
	}

	switch pkt.Type {
	case FrameTypeInitiation:
		if len(staticPub) != 32 || !VerifyMAC1(raw, staticPub) {
			// No valid MAC1: silent drop, no cookie challenge, no state update.
			return HandshakeResult{
				Action: ActionDrop,
				Packet: pkt,
				Err:    fmt.Errorf("invalid or missing MAC1 for Type 1 %s", FrameTypeName(pkt.Type)),
			}
		}

		if g.underLoad.Load() && !g.cookies.VerifyMAC2At(raw, source, now) {
			challenge := g.cookies.BuildCookieReplyAt(pkt.Initiation.SenderIndex(), source, now)
			return HandshakeResult{
				Action:      ActionCookieChallenge,
				Packet:      pkt,
				CookieReply: challenge,
				Err:         fmt.Errorf("%w for peer=%s src=%s", ErrMAC2Required, peerID, source),
			}
		}

		ts, err := pkt.Initiation.TAI64N()
		if err != nil {
			return HandshakeResult{Action: ActionDrop, Packet: pkt, Err: err}
		}
		if err := g.timestamps.Check(peerID, ts); err != nil {
			return HandshakeResult{Action: ActionReject, Packet: pkt, TAI: ts, Err: err}
		}
		return HandshakeResult{Action: ActionAccept, Packet: pkt, TAI: ts}

	case FrameTypeResponse:
		if len(staticPub) != 32 || !VerifyMAC1(raw, staticPub) {
			return HandshakeResult{
				Action: ActionDrop,
				Packet: pkt,
				Err:    fmt.Errorf("invalid or missing MAC1 for Type 2 %s", FrameTypeName(pkt.Type)),
			}
		}

		if g.underLoad.Load() && !g.cookies.VerifyMAC2At(raw, source, now) {
			// Echo the receiver index (the initiator's sender index) so the
			// challenged client can correlate the Cookie Reply.
			challenge := g.cookies.BuildCookieReplyAt(pkt.Response.ReceiverIndex(), source, now)
			return HandshakeResult{
				Action:      ActionCookieChallenge,
				Packet:      pkt,
				CookieReply: challenge,
				Err:         fmt.Errorf("%w for peer=%s src=%s", ErrMAC2Required, peerID, source),
			}
		}
		return HandshakeResult{Action: ActionAccept, Packet: pkt}

	default:
		return HandshakeResult{
			Action: ActionDrop,
			Packet: pkt,
			Err:    fmt.Errorf("%w: handshake check received Type %d", ErrUnknownFrameType, pkt.Type),
		}
	}
}

// CheckTransport verifies a Type 4 frame against the peer session's replay
// window and hard limits.
func (g *Gateway) CheckTransport(raw []byte, session *TransportSession, now time.Time) (*Transport, error) {
	if session == nil {
		return nil, fmt.Errorf("wgverify: nil transport session")
	}
	return CheckTransportFrame(raw, session, now)
}

// VerifyPacket is a low-level entry point that runs strict parsing and returns
// the parsed packet; data-plane services can combine it with the MAC/replay
// helpers directly when they need custom state ownership.
func VerifyPacket(raw []byte) (*Packet, error) { return ParseFrame(raw) }
