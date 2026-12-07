package amt

import (
	"crypto/subtle"
	"errors"
	"fmt"
	"net"
	"strconv"
	"sync"
	"time"
)

var (
	// ErrMACMismatch is returned when a Response MAC does not verify.
	ErrMACMismatch = errors.New("amt: Response MAC verification failed")
	// ErrHandshakeNotFound means no registered Request/Query session matches.
	ErrHandshakeNotFound = errors.New("amt: no completed Request/Query handshake")
	// ErrHandshakeIncomplete means a Query has not been issued for the nonce.
	ErrHandshakeIncomplete = errors.New("amt: Request/Query handshake is incomplete")
	// ErrHandshakeExpired means the handshake/session TTL elapsed.
	ErrHandshakeExpired = errors.New("amt: AMT handshake session expired")
	// ErrSubscriptionLimit means a gateway exceeded its group subscription quota.
	ErrSubscriptionLimit = errors.New("amt: gateway subscription quota exceeded")
)

const (
	DefaultMaxGroupRecordsPerUpdate   = 256
	DefaultMaxSubscriptionsPerGateway = 1024
	DefaultSessionTTL                 = 10 * time.Minute
)

// Endpoint is a UDP/IP endpoint.
type Endpoint struct {
	IP   net.IP
	Port uint16
}

// String returns the canonical host:port endpoint form.
func (e Endpoint) String() string {
	if e.IP == nil {
		return strconv.FormatUint(uint64(e.Port), 10)
	}
	return net.JoinHostPort(e.IP.String(), strconv.Itoa(int(e.Port)))
}

// FiveTuple identifies the outer UDP flow. AMT MAC binding uses the source
// address and source port; the complete tuple keys relay session state.
type FiveTuple struct {
	Protocol    uint8
	Source      Endpoint
	Destination Endpoint
}

// UDPFlow constructs a FiveTuple from Go UDP addresses.
func UDPFlow(source, destination *net.UDPAddr) FiveTuple {
	flow := FiveTuple{Protocol: 17}
	if source != nil {
		flow.Source = Endpoint{IP: source.IP, Port: uint16(source.Port)}
	}
	if destination != nil {
		flow.Destination = Endpoint{IP: destination.IP, Port: uint16(destination.Port)}
	}
	return flow
}

func (f *FiveTuple) validate() error {
	if f.Protocol != 17 {
		return fmt.Errorf("amt: UDP flow protocol must be 17, got %d", f.Protocol)
	}
	if f.Source.IP == nil || f.Source.Port == 0 {
		return errors.New("amt: valid source IP and UDP port are required")
	}
	if f.Source.IP.IsUnspecified() {
		return errors.New("amt: unspecified source IP is not a valid gateway endpoint")
	}
	return nil
}

type flowKey struct {
	protocol   uint8
	sourceIP   string
	sourcePort uint16
	destIP     string
	destPort   uint16
}

func (f FiveTuple) key() flowKey {
	return flowKey{
		protocol:   f.Protocol,
		sourceIP:   canonicalIPKey(f.Source.IP),
		sourcePort: f.Source.Port,
		destIP:     canonicalIPKey(f.Destination.IP),
		destPort:   f.Destination.Port,
	}
}

type sessionKey struct {
	flow  flowKey
	nonce uint32
}

// SessionState is the relay-side handshake state.
type SessionState uint8

const (
	StateRequested SessionState = iota
	StateQuerySent
	StateActive
	StateClosed
)

// String returns the session state name.
func (s SessionState) String() string {
	switch s {
	case StateRequested:
		return "requested"
	case StateQuerySent:
		return "query-sent"
	case StateActive:
		return "active"
	case StateClosed:
		return "closed"
	default:
		return "unknown"
	}
}

// Session is relay-side state for one gateway Request Nonce.
type Session struct {
	Key       sessionKey
	Flow      FiveTuple
	Nonce     uint32
	MAC       [MACSize]byte
	State     SessionState
	CreatedAt time.Time
	UpdatedAt time.Time
	Groups    map[string]struct{}
}

// Config configures Guard security policy.
type Config struct {
	// MaxGroupRecordsPerUpdate caps group records in one Membership Update.
	MaxGroupRecordsPerUpdate int
	// MaxSubscriptionsPerGateway caps distinct groups accumulated by one
	// source endpoint until its Teardown or session expiry.
	MaxSubscriptionsPerGateway int
	// SessionTTL bounds how long a handshake/session remains usable.
	SessionTTL time.Duration
	// Now overrides the clock; tests use it for deterministic rotation/TTL.
	Now func() time.Time
}

func (c Config) withDefaults() Config {
	if c.MaxGroupRecordsPerUpdate == 0 {
		c.MaxGroupRecordsPerUpdate = DefaultMaxGroupRecordsPerUpdate
	}
	if c.MaxSubscriptionsPerGateway == 0 {
		c.MaxSubscriptionsPerGateway = DefaultMaxSubscriptionsPerGateway
	}
	if c.SessionTTL == 0 {
		c.SessionTTL = DefaultSessionTTL
	}
	if c.Now == nil {
		c.Now = time.Now
	}
	return c
}

// Guard enforces MAC verification, handshake continuity, replay/session
// binding and per-gateway subscription quotas.
type Guard struct {
	ring *KeyRing
	cfg  Config

	mu       sync.Mutex
	sessions map[sessionKey]*Session
	// quotas maps gateway endpoint key -> group key -> session reference count.
	quotas map[string]map[string]int
}

// NewGuard creates a relay security guard backed by ring.
func NewGuard(ring *KeyRing, cfg Config) *Guard {
	if ring == nil {
		panic("amt: NewGuard requires a non-nil KeyRing")
	}
	cfg = cfg.withDefaults()
	return &Guard{
		ring:     ring,
		cfg:      cfg,
		sessions: make(map[sessionKey]*Session),
		quotas:   make(map[string]map[string]int),
	}
}

func (g *Guard) now() time.Time { return g.cfg.Now() }

// RegisterRequest records a received Request and creates a pending handshake.
func (g *Guard) RegisterRequest(flow FiveTuple, nonce uint32) (*Session, error) {
	if err := flow.validate(); err != nil {
		return nil, err
	}
	now := g.now()
	key := sessionKey{flow: flow.key(), nonce: nonce}

	g.mu.Lock()
	defer g.mu.Unlock()
	g.gcExpiredLocked(now)

	session := &Session{
		Key:       key,
		Flow:      flow,
		Nonce:     nonce,
		State:     StateRequested,
		CreatedAt: now,
		UpdatedAt: now,
		Groups:    make(map[string]struct{}),
	}
	g.sessions[key] = session
	return session, nil
}

// QueryOptions controls Query construction.
type QueryOptions struct {
	IncludeGatewayInfo bool
	LFlag              bool
	Gateway            *GatewayInfo
}

// IssueQuery mints the Response MAC for a registered Request and returns the
// encoded-ready Query packet. It marks the handshake as QuerySent.
func (g *Guard) IssueQuery(flow FiveTuple, nonce uint32, queryPayload []byte, opts QueryOptions) (*Packet, *Session, error) {
	if err := flow.validate(); err != nil {
		return nil, nil, err
	}
	mac, err := g.ring.CurrentResponseMAC(flow.Source.IP, flow.Source.Port, nonce)
	if err != nil {
		return nil, nil, err
	}
	key := sessionKey{flow: flow.key(), nonce: nonce}
	now := g.now()

	g.mu.Lock()
	session, ok := g.sessions[key]
	if !ok {
		g.mu.Unlock()
		return nil, nil, ErrHandshakeNotFound
	}
	if g.sessionExpiredLocked(session, now) {
		g.releaseSessionLocked(session)
		delete(g.sessions, key)
		g.mu.Unlock()
		return nil, nil, ErrHandshakeExpired
	}
	session.MAC = mac
	session.State = StateQuerySent
	session.UpdatedAt = now
	g.mu.Unlock()

	packet := &Packet{
		Type:         TypeMembershipQuery,
		Version:      VersionAMT,
		RequestNonce: nonce,
		MAC:          mac,
		Payload:      append([]byte(nil), queryPayload...),
		QueryLFlag:   opts.LFlag,
	}
	if opts.IncludeGatewayInfo {
		if opts.Gateway != nil {
			packet.Gateway = opts.Gateway
		} else {
			packet.Gateway = &GatewayInfo{Address: flow.Source.IP, Port: flow.Source.Port}
		}
		packet.QueryGFlag = true
	}
	return packet, session, nil
}

// UpdateResult contains the parsed update, report and updated session.
type UpdateResult struct {
	Packet  *Packet
	Report  *Report
	Session *Session
	Groups  []net.IP
}

// AcceptUpdate validates a Membership Update and applies its report to the
// gateway quota ledger.
func (g *Guard) AcceptUpdate(data []byte, flow FiveTuple) (*UpdateResult, error) {
	if err := flow.validate(); err != nil {
		return nil, err
	}
	packet, err := ParsePacket(data)
	if err != nil {
		return nil, err
	}
	if packet.Type != TypeMembershipUpdate {
		return nil, fmt.Errorf("%w: got %s", ErrWrongType, packet.Type)
	}
	if !g.ring.VerifyResponseMAC(packet.MAC[:], flow.Source.IP, flow.Source.Port, packet.RequestNonce) {
		return nil, ErrMACMismatch
	}

	report, err := ParseMembershipReport(packet.Payload)
	if err != nil {
		return nil, err
	}
	if len(report.Records) > g.cfg.MaxGroupRecordsPerUpdate {
		return nil, fmt.Errorf("%w: %d records > limit %d", ErrSubscriptionLimit, len(report.Records), g.cfg.MaxGroupRecordsPerUpdate)
	}
	groups := report.Groups()

	key := sessionKey{flow: flow.key(), nonce: packet.RequestNonce}
	now := g.now()
	g.mu.Lock()
	defer g.mu.Unlock()

	session, err := g.authorizeLocked(key, packet, now)
	if err != nil {
		return nil, err
	}
	if err := g.admitGroupsLocked(flow, session, groups); err != nil {
		return nil, err
	}
	session.State = StateActive
	session.UpdatedAt = now

	return &UpdateResult{Packet: packet, Report: report, Session: session, Groups: groups}, nil
}

// TeardownResult contains the accepted teardown and released groups.
type TeardownResult struct {
	Packet  *Packet
	Session *Session
	Groups  []net.IP
}

// AcceptTeardown strictly authenticates a Teardown and closes its session.
func (g *Guard) AcceptTeardown(data []byte, flow FiveTuple) (*TeardownResult, error) {
	if err := flow.validate(); err != nil {
		return nil, err
	}
	packet, err := ParsePacket(data)
	if err != nil {
		return nil, err
	}
	if packet.Type != TypeTeardown {
		return nil, fmt.Errorf("%w: got %s", ErrWrongType, packet.Type)
	}
	if !g.ring.VerifyResponseMAC(packet.MAC[:], flow.Source.IP, flow.Source.Port, packet.RequestNonce) {
		return nil, ErrMACMismatch
	}

	key := sessionKey{flow: flow.key(), nonce: packet.RequestNonce}
	now := g.now()
	g.mu.Lock()
	defer g.mu.Unlock()

	session, err := g.authorizeLocked(key, packet, now)
	if err != nil {
		return nil, err
	}
	groups := make([]net.IP, 0, len(session.Groups))
	for groupKey := range session.Groups {
		if ip := parseCanonicalIPKey(groupKey); ip != nil {
			groups = append(groups, ip)
		}
	}
	g.releaseSessionLocked(session)
	delete(g.sessions, key)
	session.State = StateClosed
	session.UpdatedAt = now

	return &TeardownResult{Packet: packet, Session: session, Groups: groups}, nil
}

// SessionCount returns the number of live sessions (test/observability helper).
func (g *Guard) SessionCount() int {
	g.mu.Lock()
	defer g.mu.Unlock()
	return len(g.sessions)
}

// GatewaySubscriptionCount returns the distinct group count for an endpoint.
func (g *Guard) GatewaySubscriptionCount(flow FiveTuple) int {
	g.mu.Lock()
	defer g.mu.Unlock()
	return len(g.quotas[flow.Source.String()])
}

func (g *Guard) authorizeLocked(key sessionKey, packet *Packet, now time.Time) (*Session, error) {
	session, ok := g.sessions[key]
	if !ok {
		return nil, fmt.Errorf("%w: flow=%s nonce=0x%08x", ErrHandshakeNotFound, key.flow.sourceIP+":"+strconv.Itoa(int(key.flow.sourcePort)), key.nonce)
	}
	if g.sessionExpiredLocked(session, now) {
		g.releaseSessionLocked(session)
		delete(g.sessions, key)
		return nil, ErrHandshakeExpired
	}
	if session.State < StateQuerySent {
		return nil, fmt.Errorf("%w: nonce=0x%08x", ErrHandshakeIncomplete, key.nonce)
	}
	if subtle.ConstantTimeCompare(session.MAC[:], packet.MAC[:]) != 1 {
		return nil, ErrMACMismatch
	}
	return session, nil
}

func (g *Guard) sessionExpiredLocked(session *Session, now time.Time) bool {
	return g.cfg.SessionTTL > 0 && now.Sub(session.UpdatedAt) > g.cfg.SessionTTL
}

func (g *Guard) gcExpiredLocked(now time.Time) {
	for key, session := range g.sessions {
		if g.sessionExpiredLocked(session, now) {
			g.releaseSessionLocked(session)
			delete(g.sessions, key)
		}
	}
}

func (g *Guard) admitGroupsLocked(flow FiveTuple, session *Session, groups []net.IP) error {
	gatewayKey := flow.Source.String()
	quota := g.quotas[gatewayKey]
	if quota == nil {
		quota = make(map[string]int)
		g.quotas[gatewayKey] = quota
	}

	newDistinct := make(map[string]struct{})
	contributions := make([]string, 0, len(groups))
	for _, group := range groups {
		groupKey := canonicalIPKey(group)
		if _, contributed := session.Groups[groupKey]; contributed {
			continue
		}
		contributions = append(contributions, groupKey)
		if _, exists := quota[groupKey]; !exists {
			newDistinct[groupKey] = struct{}{}
		}
	}
	if len(quota)+len(newDistinct) > g.cfg.MaxSubscriptionsPerGateway {
		return fmt.Errorf("%w: gateway %s has %d groups, limit %d",
			ErrSubscriptionLimit, gatewayKey, len(quota)+len(newDistinct), g.cfg.MaxSubscriptionsPerGateway)
	}

	for _, groupKey := range contributions {
		session.Groups[groupKey] = struct{}{}
		quota[groupKey]++
	}
	return nil
}

func (g *Guard) releaseSessionLocked(session *Session) {
	gatewayKey := session.Flow.Source.String()
	quota := g.quotas[gatewayKey]
	if quota == nil {
		return
	}
	for groupKey := range session.Groups {
		quota[groupKey]--
		if quota[groupKey] <= 0 {
			delete(quota, groupKey)
		}
		delete(session.Groups, groupKey)
	}
	if len(quota) == 0 {
		delete(g.quotas, gatewayKey)
	}
}

func parseCanonicalIPKey(key string) net.IP {
	if len(key) >= 2 && key[1] == ':' {
		kind := key[0]
		addr := key[2:]
		if kind == '4' {
			ip := net.ParseIP(addr).To4()
			if ip != nil {
				return ip
			}
		}
		if kind == '6' {
			return net.ParseIP(addr)
		}
	}
	return nil
}
