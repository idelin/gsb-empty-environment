package cookie

// Load-aware stateless MAC1/MAC2 handshake challenge manager.
//
// Pipeline for every inbound handshake packet:
//
//  1. MAC1: HMAC-BLAKE2s over the handshake message with the long-lived
//     handshake key. Packets with a bad MAC1 are dropped silently (they are
//     not legitimate handshake attempts).
//  2. Load gate: while the handshake queue is below its watermark the
//     handshake proceeds directly (no cookie required).
//  3. Under load: the packet must carry a valid rotating MAC2 cookie bound to
//     its source IP (see Authority). A valid cookie admits the handshake.
//  4. Missing/invalid cookie: a Cookie Reply carrying a fresh cookie is issued
//     only if the per-source-IP token bucket allows it; otherwise the reply
//     is rate-limited and the packet is dropped.
//
// The challenge is fully stateless on the server: the cookie token itself
// carries its period and authenticator, so no challenge table is needed.

import (
	"crypto/rand"
	"crypto/subtle"
	"net"
)

// MAC1Size is the MAC1 tag length (BLAKE2s-256).
const MAC1Size = CookieTagSize

// ComputeMAC1 returns the MAC1 authenticator for a handshake message.
func ComputeMAC1(key, message []byte) []byte {
	digest := hmacBLAKE2s(key, message)
	return digest[:]
}

// VerifyMAC1 checks a MAC1 tag in constant time.
func VerifyMAC1(key, message, mac []byte) bool {
	if len(key) == 0 || len(mac) != MAC1Size {
		return false
	}
	want := hmacBLAKE2s(key, message)
	return subtle.ConstantTimeCompare(mac, want[:]) == 1
}

// Decision is the manager's verdict for one handshake packet.
type Decision uint8

const (
	// DecisionAccept means the handshake may proceed to the handshake state
	// machine (MAC1 valid and either not under load or cookie valid).
	DecisionAccept Decision = iota
	// DecisionChallenge means the server must send a Cookie Reply containing
	// Result.Cookie; the client should retry the handshake with that cookie.
	DecisionChallenge
	// DecisionRateLimited means a cookie challenge was due but the per-IP
	// token bucket suppressed the Cookie Reply.
	DecisionRateLimited
	// DecisionBadMAC1 means the handshake message failed MAC1 verification.
	DecisionBadMAC1
)

// Handshake is one inbound handshake datagram as seen by the control plane.
type Handshake struct {
	// SourceIP is the packet source address used for cookie binding and
	// rate limiting.
	SourceIP net.IP
	// Message is the handshake bytes covered by MAC1.
	Message []byte
	// MAC1 is the received MAC1 tag.
	MAC1 []byte
	// Cookie is the echoed MAC2 cookie token (nil on the first attempt).
	Cookie []byte
}

// Result is the outcome of processing one Handshake.
type Result struct {
	// Decision is the verdict.
	Decision Decision
	// Cookie is the freshly minted cookie for a DecisionChallenge.
	Cookie []byte
}

// ManagerConfig wires the challenge components. All fields are optional;
// nil components get secure defaults.
type ManagerConfig struct {
	// Authority issues/verifies rotating cookies.
	Authority *Authority
	// Gate tracks the handshake queue watermark.
	Gate *LoadGate
	// Limiter rate-limits Cookie Replies per source IP.
	Limiter *IPLimiter
	// MAC1Key is the long-lived handshake MAC key (32 bytes recommended).
	// A random key is generated when empty; inject a stable key in tests and
	// multi-process deployments.
	MAC1Key []byte
}

// Manager is safe for concurrent use.
type Manager struct {
	auth    *Authority
	gate    *LoadGate
	limiter *IPLimiter
	mac1Key []byte
}

// NewManager constructs a Manager from cfg, filling defaults.
func NewManager(cfg ManagerConfig) *Manager {
	auth := cfg.Authority
	if auth == nil {
		auth = NewAuthority(AuthorityConfig{})
	}
	gate := cfg.Gate
	if gate == nil {
		gate = NewLoadGate(1024)
	}
	limiter := cfg.Limiter
	if limiter == nil {
		limiter = NewIPLimiter(IPLimiterConfig{RatePerSecond: 20, Burst: 40})
	}
	key := cfg.MAC1Key
	if len(key) == 0 {
		key = make([]byte, MAC1Size)
		if _, err := rand.Read(key); err != nil {
			panic("cookie: failed to generate MAC1 key: " + err.Error())
		}
	} else {
		key = append([]byte(nil), key...)
	}
	return &Manager{auth: auth, gate: gate, limiter: limiter, mac1Key: key}
}

// MAC1Key returns a copy of the configured MAC1 key.
func (m *Manager) MAC1Key() []byte { return append([]byte(nil), m.mac1Key...) }

// Authority exposes the cookie authority (e.g. for clock injection in tests).
func (m *Manager) Authority() *Authority { return m.auth }

// Gate exposes the load gate.
func (m *Manager) Gate() *LoadGate { return m.gate }

// Limiter exposes the per-IP limiter.
func (m *Manager) Limiter() *IPLimiter { return m.limiter }

// Process evaluates one handshake packet and returns the control decision.
// It never blocks and performs no network I/O; the caller sends the Cookie
// Reply when Decision is DecisionChallenge.
func (m *Manager) Process(h Handshake) Result {
	if !VerifyMAC1(m.mac1Key, h.Message, h.MAC1) {
		return Result{Decision: DecisionBadMAC1}
	}

	if !m.gate.UnderLoad() {
		return Result{Decision: DecisionAccept}
	}

	// Under load: a valid rotating MAC2 cookie admits the handshake.
	if m.auth.Verify(h.Cookie, h.SourceIP) {
		return Result{Decision: DecisionAccept}
	}

	// No valid cookie: rate-limit the challenge reply per source IP.
	if !m.limiter.Allow(h.SourceIP) {
		return Result{Decision: DecisionRateLimited}
	}
	return Result{Decision: DecisionChallenge, Cookie: m.auth.Mint(h.SourceIP)}
}

// BuildCookieReply is a convenience that produces the opaque Cookie Reply
// payload carried to the client. In this core the reply body is the cookie
// token (which embeds its MAC2 tag); the transport may wrap it in its
// protocol envelope.
func (m *Manager) BuildCookieReply(src net.IP) []byte {
	return m.auth.Mint(src)
}
