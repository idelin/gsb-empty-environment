package grllgr

import (
	"context"
	"errors"
	"fmt"
	"net/netip"
	"sort"
	"strings"
	"sync"
	"time"
)

var (
	// ErrUnknownPeer is returned when an operation references an unconfigured peer.
	ErrUnknownPeer = errors.New("grllgr: unknown peer")

	// ErrPeerExists is returned when adding a duplicate peer ID.
	ErrPeerExists = errors.New("grllgr: peer already configured")

	// ErrSessionNotConnected is returned for route updates on a down session.
	ErrSessionNotConnected = errors.New("grllgr: BGP session is not established")

	// ErrInvalidTransition is returned for an impossible session transition.
	ErrInvalidTransition = errors.New("grllgr: invalid session transition")

	// ErrInvalidPrefix is returned when a route prefix is unusable.
	ErrInvalidPrefix = errors.New("grllgr: invalid prefix")
)

// ChangeType identifies a state-machine or RIB mutation.
type ChangeType string

const (
	ChangePeerAdded           ChangeType = "peer_added"
	ChangeSessionUp           ChangeType = "session_up"
	ChangeSessionDown         ChangeType = "session_down"
	ChangePhase               ChangeType = "phase_transition"
	ChangeRouteUpdated        ChangeType = "route_updated"
	ChangeRouteWithdrawn      ChangeType = "route_withdrawn"
	ChangeRouteMarkedStale    ChangeType = "route_marked_gr_stale"
	ChangeRoutePromotedLLGR   ChangeType = "route_promoted_llgr_stale"
	ChangeRoutePurged         ChangeType = "route_purged"
	ChangeRestartTimerExpired ChangeType = "restart_timer_expired"
	ChangeLLGRTimerExpired    ChangeType = "llgr_timer_expired"
	ChangeEORReceived         ChangeType = "end_of_rib_received"
	ChangeDeferralExpired     ChangeType = "selection_deferral_timer_expired"
)

// Cleanup reasons are returned in Change.Reason.
const (
	ReasonGRUnavailable          = "gr_capability_unavailable"
	ReasonForwardingStateInvalid = "forwarding_state_invalid"
	ReasonNOLLGR                 = "no_llgr_community"
	ReasonLLGRUnavailable        = "llgr_capability_unavailable"
	ReasonLLGRTimerExpired       = "llgr_stale_timer_expired"
	ReasonEORExhausted           = "eor_not_refreshed"
	ReasonDeferralTimeout        = "selection_deferral_timer_expired"
	ReasonExplicitWithdraw       = "explicit_withdrawal"
)

// Change describes one deterministic state or RIB transition.
type Change struct {
	Type       ChangeType
	Time       time.Time
	PeerID     string
	Family     Family
	Prefix     netip.Prefix
	Reason     string
	Generation uint64
	State      RouteState
}

// Config configures Manager timer defaults and its clock.
type Config struct {
	Clock                    Clock
	RestartTimeout           time.Duration
	LLGRStaleTimeout         time.Duration
	SelectionDeferralTimeout time.Duration
}

// Option configures a Manager.
type Option func(*Config)

// WithClock sets the clock used by timer and event timestamps.
func WithClock(clock Clock) Option {
	return func(config *Config) {
		config.Clock = clock
	}
}

// WithTimerDefaults sets the default Restart, LLGR, and Selection Deferral
// durations. Per-peer or capability durations take precedence when positive.
func WithTimerDefaults(restart, llgrStale, selectionDeferral time.Duration) Option {
	return func(config *Config) {
		config.RestartTimeout = restart
		config.LLGRStaleTimeout = llgrStale
		config.SelectionDeferralTimeout = selectionDeferral
	}
}

// PeerConfig configures one BGP adjacency and its effective capabilities.
type PeerConfig struct {
	ID                       string
	Capabilities             Capabilities
	RestartTimeout           time.Duration
	LLGRStaleTimeout         time.Duration
	SelectionDeferralTimeout time.Duration
}

// Manager coordinates session state machines, the RIB selector, and timer
// driven incremental cleanup.
type Manager struct {
	mu    sync.Mutex
	cfg   Config
	rib   *RIB
	peers map[string]*session
}

// NewManager creates a Manager with standard-library-only in-memory state.
func NewManager(options ...Option) *Manager {
	config := Config{
		Clock:                    SystemClock{},
		RestartTimeout:           120 * time.Second,
		LLGRStaleTimeout:         24 * time.Hour,
		SelectionDeferralTimeout: 120 * time.Second,
	}
	for _, option := range options {
		option(&config)
	}
	if config.Clock == nil {
		config.Clock = SystemClock{}
	}
	if config.RestartTimeout <= 0 {
		config.RestartTimeout = 120 * time.Second
	}
	if config.LLGRStaleTimeout <= 0 {
		config.LLGRStaleTimeout = 24 * time.Hour
	}
	if config.SelectionDeferralTimeout <= 0 {
		config.SelectionDeferralTimeout = 120 * time.Second
	}

	return &Manager{
		cfg:   config,
		rib:   NewRIB(),
		peers: make(map[string]*session),
	}
}

// RIB returns the underlying RIB. Direct mutation bypasses Manager lifecycle
// bookkeeping; prefer Manager route methods for control-plane updates.
func (m *Manager) RIB() *RIB {
	return m.rib
}

func (m *Manager) now() time.Time {
	return m.cfg.Clock.Now()
}

// AddPeer registers a neighbor and its negotiated per-family capabilities.
func (m *Manager) AddPeer(config PeerConfig) error {
	if strings.TrimSpace(config.ID) == "" {
		return fmt.Errorf("%w: empty peer id", ErrInvalidTransition)
	}

	m.mu.Lock()
	defer m.mu.Unlock()
	if _, exists := m.peers[config.ID]; exists {
		return fmt.Errorf("%w: %s", ErrPeerExists, config.ID)
	}

	peer := &session{
		config:   config,
		families: make(map[Family]*familyRuntime, len(config.Capabilities.Families)),
	}
	for family, capability := range config.Capabilities.Families {
		peer.families[family] = &familyRuntime{
			family:       family,
			capabilities: capability,
			phase:        PhaseDown,
		}
	}
	m.peers[config.ID] = peer
	return nil
}

// RemovePeer removes a peer and all of its RIB routes.
func (m *Manager) RemovePeer(peerID string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.peers[peerID]; !ok {
		return fmt.Errorf("%w: %s", ErrUnknownPeer, peerID)
	}
	for _, route := range m.rib.RoutesForPeer(peerID) {
		_, _ = m.rib.Remove(route.Key())
	}
	delete(m.peers, peerID)
	return nil
}

// SessionUp marks a BGP TCP/BGP session established and starts the
// SelectionDeferral window for every configured family.
func (m *Manager) SessionUp(peerID string) ([]Change, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	peer, ok := m.peers[peerID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPeer, peerID)
	}
	if peer.connected {
		return nil, nil
	}

	now := m.now()
	peer.connected = true
	peer.generation++
	changes := []Change{{
		Type:       ChangeSessionUp,
		Time:       now,
		PeerID:     peerID,
		Generation: peer.generation,
	}}

	for _, route := range m.rib.RoutesForPeer(peerID) {
		m.ensureFamilyLocked(peer, route.Path.Family)
	}

	for _, family := range m.sortedFamiliesLocked(peer) {
		runtime := m.ensureFamilyLocked(peer, family)
		runtime.phase = PhaseReconcile
		runtime.eorReceived = false
		runtime.eorAt = time.Time{}
		runtime.lastReconcileAt = time.Time{}
		runtime.reconciledGen = 0
		runtime.deferralDeadline = now.Add(m.deferralTimeout(peer, runtime))
		changes = append(changes, Change{
			Type:       ChangePhase,
			Time:       now,
			PeerID:     peerID,
			Family:     family,
			Generation: peer.generation,
			Reason:     string(PhaseReconcile),
		})
	}
	return changes, nil
}

// SessionDown applies the GR/LLGR drop transition. Families with usable GR
// F-bit state become Stale; families without legal retention state have
// their routes removed immediately.
func (m *Manager) SessionDown(peerID string, event DropEvent) ([]Change, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	peer, ok := m.peers[peerID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPeer, peerID)
	}
	if !peer.connected {
		return nil, fmt.Errorf("%w: %s", ErrInvalidTransition, peerID)
	}

	at := event.At
	if at.IsZero() {
		at = m.now()
	}
	peer.connected = false

	changes := []Change{{
		Type:   ChangeSessionDown,
		Time:   at,
		PeerID: peerID,
		Reason: string(event.Reason),
	}}

	routes := m.rib.RoutesForPeer(peerID)
	sort.SliceStable(routes, func(i, j int) bool {
		return routes[i].Path.Prefix.String() < routes[j].Path.Prefix.String()
	})

	familySet := make(map[Family]struct{})
	for _, route := range routes {
		familySet[route.Path.Family] = struct{}{}
	}
	for family := range peer.families {
		familySet[family] = struct{}{}
	}

	handled := make(map[Family]bool)
	for _, route := range routes {
		family := route.Path.Family
		runtime := m.ensureFamilyLocked(peer, family)
		forwardingState := event.forwardingState(family, runtime.capabilities)
		retentionAllowed := runtime.capabilities.GR.Capable && forwardingState

		if retentionAllowed {
			deadline := at.Add(m.restartTimeout(peer, runtime))
			key := route.Key()
			_, _ = m.rib.Mutate(key, func(current *Route) {
				current.State = StateGRStale
				current.StaleSince = at
				current.LLGRSince = time.Time{}
				current.GRDeadline = deadline
				current.LLGRDeadline = time.Time{}
				current.Path.Communities = RemoveCommunity(current.Path.Communities, CommunityLLGRStale)
			})

			runtime.phase = PhaseGRStale
			runtime.dropAt = at
			runtime.restartDeadline = deadline
			runtime.llgrDeadline = time.Time{}
			runtime.deferralDeadline = time.Time{}
			runtime.eorReceived = false
			runtime.eorAt = time.Time{}

			changes = append(changes, Change{
				Type:   ChangeRouteMarkedStale,
				Time:   at,
				PeerID: peerID,
				Family: family,
				Prefix: route.Path.Prefix,
				State:  StateGRStale,
			})
		} else {
			reason := ReasonGRUnavailable
			if !forwardingState {
				reason = ReasonForwardingStateInvalid
			}
			_, _ = m.rib.Remove(route.Key())
			runtime.phase = PhaseDown
			runtime.dropAt = at
			runtime.restartDeadline = time.Time{}
			runtime.llgrDeadline = time.Time{}
			runtime.deferralDeadline = time.Time{}
			runtime.eorReceived = false
			runtime.eorAt = time.Time{}
			changes = append(changes, Change{
				Type:   ChangeRoutePurged,
				Time:   at,
				PeerID: peerID,
				Family: family,
				Prefix: route.Path.Prefix,
				Reason: reason,
				State:  route.State,
			})
		}
		handled[family] = true
	}

	for _, family := range sortedFamilySet(familySet) {
		if handled[family] {
			continue
		}
		runtime := m.ensureFamilyLocked(peer, family)
		forwardingState := event.forwardingState(family, runtime.capabilities)
		if runtime.capabilities.GR.Capable && forwardingState {
			deadline := at.Add(m.restartTimeout(peer, runtime))
			runtime.phase = PhaseGRStale
			runtime.dropAt = at
			runtime.restartDeadline = deadline
			runtime.llgrDeadline = time.Time{}
			runtime.deferralDeadline = time.Time{}
			changes = append(changes, Change{
				Type:   ChangePhase,
				Time:   at,
				PeerID: peerID,
				Family: family,
				Reason: string(PhaseGRStale),
			})
		} else {
			runtime.phase = PhaseDown
			runtime.restartDeadline = time.Time{}
			runtime.llgrDeadline = time.Time{}
			runtime.deferralDeadline = time.Time{}
			changes = append(changes, Change{
				Type:   ChangePhase,
				Time:   at,
				PeerID: peerID,
				Family: family,
				Reason: ReasonGRUnavailable,
			})
		}
	}

	return changes, nil
}

// UpsertRoute inserts or refreshes one route from a connected peer. A route
// updated by the current session generation becomes Fresh and is eligible for
// EOR reconciliation.
func (m *Manager) UpsertRoute(path Path) ([]Change, error) {
	if path.PeerID == "" {
		return nil, fmt.Errorf("%w: empty peer id", ErrInvalidTransition)
	}
	if !path.Prefix.IsValid() {
		return nil, fmt.Errorf("%w: %q", ErrInvalidPrefix, path.Prefix.String())
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	peer, ok := m.peers[path.PeerID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPeer, path.PeerID)
	}
	if !peer.connected {
		return nil, fmt.Errorf("%w: %s", ErrSessionNotConnected, path.PeerID)
	}

	if !path.Family.Valid() {
		path.Family = FamilyFromPrefix(path.Prefix)
	}
	if !path.Family.Valid() {
		return nil, fmt.Errorf("%w: unknown family", ErrInvalidPrefix)
	}

	route := Route{
		Path:              path.Clone(),
		State:             StateFresh,
		RefreshGeneration: peer.generation,
	}
	m.rib.Upsert(route)

	runtime := m.ensureFamilyLocked(peer, path.Family)
	if runtime.phase == PhaseDown || runtime.phase == PhaseExpired {
		runtime.phase = PhaseReconcile
		runtime.eorReceived = false
		runtime.deferralDeadline = m.now().Add(m.deferralTimeout(peer, runtime))
	}

	return []Change{{
		Type:       ChangeRouteUpdated,
		Time:       m.now(),
		PeerID:     path.PeerID,
		Family:     path.Family,
		Prefix:     path.Prefix,
		Generation: peer.generation,
		State:      StateFresh,
	}}, nil
}

// WithdrawRoute removes one prefix path immediately, including a stale path
// withdrawn by the reconnecting peer before EOR.
func (m *Manager) WithdrawRoute(prefix netip.Prefix, peerID string) ([]Change, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	peer, ok := m.peers[peerID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPeer, peerID)
	}
	if !peer.connected {
		return nil, fmt.Errorf("%w: %s", ErrSessionNotConnected, peerID)
	}

	key := RouteKey{Prefix: prefix, PeerID: peerID}
	removed, ok := m.rib.Remove(key)
	if !ok {
		return nil, nil
	}

	return []Change{{
		Type:   ChangeRouteWithdrawn,
		Time:   m.now(),
		PeerID: peerID,
		Family: removed.Path.Family,
		Prefix: prefix,
		Reason: ReasonExplicitWithdraw,
		State:  removed.State,
	}}, nil
}

// EndOfRIB marks EOR received for the given families. If no families are
// supplied, every configured family for the peer is reconciled immediately.
// Routes not refreshed in the current session generation are purged.
func (m *Manager) EndOfRIB(peerID string, families ...Family) ([]Change, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	peer, ok := m.peers[peerID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPeer, peerID)
	}
	if !peer.connected {
		return nil, fmt.Errorf("%w: %s", ErrSessionNotConnected, peerID)
	}

	now := m.now()
	if len(families) == 0 {
		families = m.sortedFamiliesLocked(peer)
	} else {
		sort.Slice(families, func(i, j int) bool { return familyLess(families[i], families[j]) })
	}

	var changes []Change
	for _, family := range families {
		runtime := m.ensureFamilyLocked(peer, family)
		if runtime.phase == PhaseUp && runtime.eorReceived {
			continue
		}
		changes = append(changes, m.reconcileLocked(
			peer, family, now, ChangeEORReceived, ReasonEORExhausted,
		)...)
	}
	return changes, nil
}

// ProcessTimers processes all deadlines using the configured clock.
func (m *Manager) ProcessTimers() []Change {
	return m.ProcessAt(m.now())
}

// ProcessAt processes every deadline not after now. Cascading GR -> LLGR
// transitions are processed in the same call when the clock has jumped past
// multiple deadlines.
func (m *Manager) ProcessAt(now time.Time) []Change {
	m.mu.Lock()
	defer m.mu.Unlock()

	var changes []Change
	for {
		progressed := false
		for _, peerID := range m.sortedPeerIDsLocked() {
			peer := m.peers[peerID]
			for _, family := range m.sortedFamiliesLocked(peer) {
				runtime := peer.families[family]
				switch runtime.phase {
				case PhaseGRStale:
					if !now.Before(runtime.restartDeadline) {
						changes = append(changes, m.expireGRRestartLocked(peer, family, runtime)...)
						progressed = true
					}
				case PhaseLLGRStale:
					if !now.Before(runtime.llgrDeadline) {
						changes = append(changes, m.expireLLGRTimerLocked(peer, family, runtime)...)
						progressed = true
					}
				case PhaseReconcile:
					if !runtime.llgrDeadline.IsZero() && !now.Before(runtime.llgrDeadline) {
						changes = append(changes, m.purgeLLGRRoutesLocked(
							peer, family, runtime.llgrDeadline, ChangeLLGRTimerExpired, ReasonLLGRTimerExpired,
						)...)
						progressed = true
					} else if !runtime.deferralDeadline.IsZero() && !now.Before(runtime.deferralDeadline) {
						changes = append(changes, m.reconcileLocked(
							peer, family, now, ChangeDeferralExpired, ReasonDeferralTimeout,
						)...)
						progressed = true
					}
				}
			}
		}
		if !progressed {
			break
		}
	}
	return changes
}

// Advance advances a FakeClock-backed Manager and processes due timers.
// With a non-fake clock it only processes currently due deadlines.
func (m *Manager) Advance(duration time.Duration) []Change {
	if fakeClock, ok := m.cfg.Clock.(*FakeClock); ok {
		fakeClock.Advance(duration)
	}
	return m.ProcessTimers()
}

// Run polls ProcessTimers until ctx is canceled.
func (m *Manager) Run(ctx context.Context, interval time.Duration) error {
	if interval <= 0 {
		interval = time.Second
	}
	ticker := time.NewTicker(interval)
	defer ticker.Stop()

	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-ticker.C:
			m.ProcessTimers()
		}
	}
}

// Best returns the selected route for prefix.
func (m *Manager) Best(prefix netip.Prefix) (Route, bool) {
	return m.rib.Best(prefix)
}

// BestByPrefix returns the current best route for every prefix.
func (m *Manager) BestByPrefix() map[netip.Prefix]Route {
	return m.rib.BestByPrefix()
}

// Snapshot returns all RIB routes.
func (m *Manager) Snapshot() []Route {
	return m.rib.Routes()
}

// PeerStatus returns an immutable snapshot of one peer's state machines.
func (m *Manager) PeerStatus(peerID string) (PeerStatus, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	peer, ok := m.peers[peerID]
	if !ok {
		return PeerStatus{}, false
	}
	return m.peerStatusLocked(peer), true
}

// PeerStatuses returns snapshots for all peers in stable ID order.
func (m *Manager) PeerStatuses() []PeerStatus {
	m.mu.Lock()
	defer m.mu.Unlock()

	statuses := make([]PeerStatus, 0, len(m.peers))
	for _, peerID := range m.sortedPeerIDsLocked() {
		statuses = append(statuses, m.peerStatusLocked(m.peers[peerID]))
	}
	return statuses
}

func (m *Manager) peerStatusLocked(peer *session) PeerStatus {
	status := PeerStatus{
		ID:         peer.config.ID,
		Connected:  peer.connected,
		Generation: peer.generation,
		Families:   make([]FamilyStatus, 0, len(peer.families)),
	}
	routeCounts := make(map[Family]int)
	for _, route := range m.rib.RoutesForPeer(peer.config.ID) {
		routeCounts[route.Path.Family]++
	}
	for _, family := range m.sortedFamiliesLocked(peer) {
		runtime := peer.families[family]
		status.Families = append(status.Families, FamilyStatus{
			Family:           family,
			Phase:            runtime.phase,
			EORReceived:      runtime.eorReceived,
			DropAt:           runtime.dropAt,
			RestartDeadline:  runtime.restartDeadline,
			LLGRDeadline:     runtime.llgrDeadline,
			DeferralDeadline: runtime.deferralDeadline,
			RouteCount:       routeCounts[family],
		})
	}
	return status
}

func (m *Manager) ensureFamilyLocked(peer *session, family Family) *familyRuntime {
	runtime, ok := peer.families[family]
	if !ok {
		runtime = &familyRuntime{
			family: family,
			phase:  PhaseDown,
		}
		peer.families[family] = runtime
	}
	if capability, ok := peer.config.Capabilities.Families[family]; ok {
		runtime.capabilities = capability
		runtime.family = family
	}
	return runtime
}

func (m *Manager) sortedPeerIDsLocked() []string {
	ids := make([]string, 0, len(m.peers))
	for id := range m.peers {
		ids = append(ids, id)
	}
	sort.Strings(ids)
	return ids
}

func (m *Manager) sortedFamiliesLocked(peer *session) []Family {
	families := make([]Family, 0, len(peer.families))
	for family := range peer.families {
		families = append(families, family)
	}
	sort.Slice(families, func(i, j int) bool { return familyLess(families[i], families[j]) })
	return families
}

func sortedFamilySet(families map[Family]struct{}) []Family {
	result := make([]Family, 0, len(families))
	for family := range families {
		result = append(result, family)
	}
	sort.Slice(result, func(i, j int) bool { return familyLess(result[i], result[j]) })
	return result
}

func (m *Manager) restartTimeout(peer *session, runtime *familyRuntime) time.Duration {
	if peer.config.RestartTimeout > 0 {
		return peer.config.RestartTimeout
	}
	if peer.config.Capabilities.RestartTime > 0 {
		return peer.config.Capabilities.RestartTime
	}
	return m.cfg.RestartTimeout
}

func (m *Manager) llgrTimeout(peer *session, runtime *familyRuntime) time.Duration {
	if peer.config.LLGRStaleTimeout > 0 {
		return peer.config.LLGRStaleTimeout
	}
	if runtime.capabilities.LLGR.StaleTime > 0 {
		return runtime.capabilities.LLGR.StaleTime
	}
	return m.cfg.LLGRStaleTimeout
}

func (m *Manager) deferralTimeout(peer *session, runtime *familyRuntime) time.Duration {
	if peer.config.SelectionDeferralTimeout > 0 {
		return peer.config.SelectionDeferralTimeout
	}
	return m.cfg.SelectionDeferralTimeout
}

func (m *Manager) expireGRRestartLocked(peer *session, family Family, runtime *familyRuntime) []Change {
	at := runtime.restartDeadline
	llgrWindow := m.llgrTimeout(peer, runtime)
	changes := []Change{{
		Type:   ChangeRestartTimerExpired,
		Time:   at,
		PeerID: peer.config.ID,
		Family: family,
		Reason: "restart_timer_expired",
	}}

	routes := m.rib.RoutesForPeer(peer.config.ID)
	sort.SliceStable(routes, func(i, j int) bool {
		return routes[i].Path.Prefix.String() < routes[j].Path.Prefix.String()
	})

	retainedLLGR := false
	for _, route := range routes {
		if route.Path.Family != family || route.State != StateGRStale {
			continue
		}

		hasNOLLGR := route.Path.HasCommunity(CommunityNoLLGR)
		llgrAllowed := runtime.capabilities.LLGR.Capable && llgrWindow > 0 && !hasNOLLGR
		if !llgrAllowed {
			reason := ReasonLLGRUnavailable
			if hasNOLLGR {
				reason = ReasonNOLLGR
			}
			_, _ = m.rib.Remove(route.Key())
			changes = append(changes, Change{
				Type:   ChangeRoutePurged,
				Time:   at,
				PeerID: peer.config.ID,
				Family: family,
				Prefix: route.Path.Prefix,
				Reason: reason,
				State:  route.State,
			})
			continue
		}

		deadline := at.Add(llgrWindow)
		_, _ = m.rib.Mutate(route.Key(), func(current *Route) {
			current.State = StateLLGRStale
			current.LLGRSince = at
			current.GRDeadline = time.Time{}
			current.LLGRDeadline = deadline
			current.Path.Communities = AddCommunity(current.Path.Communities, CommunityLLGRStale)
		})
		retainedLLGR = true
		changes = append(changes, Change{
			Type:   ChangeRoutePromotedLLGR,
			Time:   at,
			PeerID: peer.config.ID,
			Family: family,
			Prefix: route.Path.Prefix,
			Reason: string(StateLLGRStale),
			State:  StateLLGRStale,
		})
	}

	if retainedLLGR {
		runtime.phase = PhaseLLGRStale
		runtime.restartDeadline = time.Time{}
		runtime.llgrDeadline = at.Add(llgrWindow)
		changes = append(changes, Change{
			Type:   ChangePhase,
			Time:   at,
			PeerID: peer.config.ID,
			Family: family,
			Reason: string(PhaseLLGRStale),
		})
	} else {
		runtime.phase = PhaseExpired
		runtime.restartDeadline = time.Time{}
		runtime.llgrDeadline = time.Time{}
		changes = append(changes, Change{
			Type:   ChangePhase,
			Time:   at,
			PeerID: peer.config.ID,
			Family: family,
			Reason: string(PhaseExpired),
		})
	}
	return changes
}

func (m *Manager) expireLLGRTimerLocked(peer *session, family Family, runtime *familyRuntime) []Change {
	changes := m.purgeLLGRRoutesLocked(
		peer, family, runtime.llgrDeadline, ChangeLLGRTimerExpired, ReasonLLGRTimerExpired,
	)
	runtime.phase = PhaseExpired
	runtime.llgrDeadline = time.Time{}
	return changes
}

func (m *Manager) purgeLLGRRoutesLocked(peer *session, family Family, at time.Time, trigger ChangeType, reason string) []Change {
	changes := []Change{{
		Type:   trigger,
		Time:   at,
		PeerID: peer.config.ID,
		Family: family,
		Reason: reason,
	}}

	routes := m.rib.RoutesForPeer(peer.config.ID)
	sort.SliceStable(routes, func(i, j int) bool {
		return routes[i].Path.Prefix.String() < routes[j].Path.Prefix.String()
	})
	for _, route := range routes {
		if route.Path.Family != family || route.State != StateLLGRStale {
			continue
		}
		_, _ = m.rib.Remove(route.Key())
		changes = append(changes, Change{
			Type:   ChangeRoutePurged,
			Time:   at,
			PeerID: peer.config.ID,
			Family: family,
			Prefix: route.Path.Prefix,
			Reason: reason,
			State:  route.State,
		})
	}
	runtime := peer.families[family]
	runtime.llgrDeadline = time.Time{}
	return changes
}

func (m *Manager) reconcileLocked(peer *session, family Family, at time.Time, trigger ChangeType, reason string) []Change {
	runtime := m.ensureFamilyLocked(peer, family)
	changes := []Change{{
		Type:       trigger,
		Time:       at,
		PeerID:     peer.config.ID,
		Family:     family,
		Reason:     reason,
		Generation: peer.generation,
	}}

	routes := m.rib.RoutesForPeer(peer.config.ID)
	sort.SliceStable(routes, func(i, j int) bool {
		return routes[i].Path.Prefix.String() < routes[j].Path.Prefix.String()
	})
	for _, route := range routes {
		if route.Path.Family != family || route.RefreshGeneration == peer.generation {
			continue
		}
		removed, ok := m.rib.Remove(route.Key())
		if !ok {
			continue
		}
		changes = append(changes, Change{
			Type:       ChangeRoutePurged,
			Time:       at,
			PeerID:     peer.config.ID,
			Family:     family,
			Prefix:     removed.Path.Prefix,
			Reason:     reason,
			State:      removed.State,
			Generation: peer.generation,
		})
	}

	runtime.phase = PhaseUp
	runtime.eorReceived = true
	runtime.eorAt = at
	runtime.deferralDeadline = time.Time{}
	runtime.restartDeadline = time.Time{}
	runtime.llgrDeadline = time.Time{}
	runtime.lastReconcileAt = at
	runtime.reconciledGen = peer.generation
	return changes
}
