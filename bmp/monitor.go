package bmp

import (
	"time"
)

// EoRKey identifies an End-of-RIB marker for one AFI/SAFI.
type EoRKey struct {
	AFI  uint16
	SAFI uint8
}

// RouteKey is the comparable primary key of a route within one view.
type RouteKey struct {
	AFI       uint16
	PrefixLen uint8
	Addr      [16]byte
}

// RouteEntry is the stored, view-local state of one announced prefix.
type RouteEntry struct {
	Prefix      Prefix
	LocalPref   *uint32
	MED         *uint32
	Communities []uint32
	NextHop     []byte
	Attributes  []BGPAttribute
	ObservedAt  time.Time
}

func routeKey(p Prefix) RouteKey {
	k := RouteKey{AFI: p.AFI, PrefixLen: p.PrefixLen}
	copy(k.Addr[:], p.IP.To16())
	return k
}

// DiffKind classifies a Pre-Policy vs Post-Policy route difference.
type DiffKind uint8

const (
	DiffRejected DiffKind = iota
	DiffModified
	DiffOnlyPostPolicy
)

// String returns the canonical diff kind name.
func (d DiffKind) String() string {
	switch d {
	case DiffRejected:
		return "rejected"
	case DiffModified:
		return "modified"
	case DiffOnlyPostPolicy:
		return "only-post-policy"
	default:
		return "unknown"
	}
}

// AttrDiff captures a changed scalar policy attribute.
type AttrDiff struct {
	Before *uint32
	After  *uint32
}

// RouteDiff describes one difference between two policy views.
type RouteDiff struct {
	Kind               DiffKind
	Prefix             Prefix
	LocalPrefChanged   bool
	LocalPref          AttrDiff
	MEDChanged         bool
	MED                AttrDiff
	CommunitiesChanged bool
	PreCommunities     []uint32
	PostCommunities    []uint32
}

// StatSample is the tracked state of one statistic counter or gauge.
type StatSample struct {
	Type      uint16
	AFI       uint16
	SAFI      uint8
	Kind      StatKind
	Value     uint64
	LastValue uint64
	Delta     uint64
	Reset     bool
	UpdatedAt time.Time
}

type statKey struct {
	Type uint16
	AFI  uint16
	SAFI uint8
}

type peerState struct {
	header PeerHeader
	up     bool
	upAt   time.Time
	downAt time.Time
	reason uint8
	views  map[ViewType]map[RouteKey]*RouteEntry
	eor    map[ViewType]map[EoRKey]bool
	stats  map[statKey]*StatSample
}

func newPeerState(ph PeerHeader) *peerState {
	return &peerState{
		header: ph,
		views:  map[ViewType]map[RouteKey]*RouteEntry{},
		eor:    map[ViewType]map[EoRKey]bool{},
		stats:  map[statKey]*StatSample{},
	}
}

// Monitor is the BMP session state machine. It is safe for single-goroutine
// use; pair it with an external mutex when fed from multiple goroutines.
type Monitor struct {
	started    bool
	terminated bool
	peers      map[PeerKey]*peerState
}

// NewMonitor creates an empty BMP session monitor.
func NewMonitor() *Monitor {
	return &Monitor{peers: map[PeerKey]*peerState{}}
}

// HandleBytes decodes and applies one complete BMP message.
func (m *Monitor) HandleBytes(b []byte) (*Message, error) {
	msg, err := Decode(b)
	if err != nil {
		return nil, err
	}
	if err := m.HandleMessage(msg); err != nil {
		return msg, err
	}
	return msg, nil
}

// HandleMessage applies one decoded BMP message to the state machine.
func (m *Monitor) HandleMessage(msg *Message) error {
	switch {
	case msg.Initiation != nil:
		if m.terminated {
			return ErrSessionTerminated
		}
		m.started = true
		return nil
	case msg.Termination != nil:
		if !m.started {
			return ErrInvalidTransition
		}
		m.terminated = true
		return nil
	case msg.PeerUp != nil:
		return m.handlePeerUp(msg.PeerUp)
	case msg.PeerDown != nil:
		return m.handlePeerDown(msg.PeerDown)
	case msg.RouteMonitor != nil:
		return m.handleRouteMonitor(msg.RouteMonitor)
	case msg.Stats != nil:
		return m.handleStats(msg.Stats)
	default:
		return ErrEmptyMessage
	}
}

func (m *Monitor) requireSession() error {
	if m.terminated {
		return ErrSessionTerminated
	}
	if !m.started {
		return ErrInvalidTransition
	}
	return nil
}

func (m *Monitor) handlePeerUp(u *PeerUpNotification) error {
	if err := m.requireSession(); err != nil {
		return err
	}
	if u.SentOpen == nil || u.RecvOpen == nil {
		return ErrInvalidBGP
	}
	key := u.Peer.Key()
	st, ok := m.peers[key]
	if !ok {
		st = newPeerState(u.Peer)
		m.peers[key] = st
	}
	if st.up {
		return ErrInvalidTransition
	}
	st.header = u.Peer
	st.up = true
	st.upAt = u.Peer.Timestamp()
	st.reason = 0
	st.downAt = time.Time{}
	return nil
}

func (m *Monitor) handlePeerDown(d *PeerDownNotification) error {
	if err := m.requireSession(); err != nil {
		return err
	}
	st, ok := m.peers[d.Peer.Key()]
	if !ok {
		return ErrUnknownPeer
	}
	if !st.up {
		return ErrInvalidTransition
	}
	if (d.Reason == PeerDownLocalSystemClosed || d.Reason == PeerDownRemoteNotification) &&
		(d.Notification == nil || d.Notification.Type != BGPTypeNotification) {
		return ErrInvalidReason
	}
	if (d.Reason == PeerDownLocalNoNotification || d.Reason == PeerDownRemoteNoNotification ||
		d.Reason == PeerDownPeerDeconfigured) && d.Notification != nil {
		return ErrInvalidReason
	}
	// Atomic clear: every view and every EoR marker is discarded before the
	// peer is marked down, so no ghost route can remain.
	st.views = map[ViewType]map[RouteKey]*RouteEntry{}
	st.eor = map[ViewType]map[EoRKey]bool{}
	st.up = false
	st.reason = d.Reason
	st.downAt = d.Peer.Timestamp()
	return nil
}

func (m *Monitor) handleRouteMonitor(rm *RouteMonitoringMessage) error {
	if err := m.requireSession(); err != nil {
		return err
	}
	view, err := rm.Peer.View()
	if err != nil {
		return err
	}
	st, err := m.requirePeer(rm.Peer)
	if err != nil {
		return err
	}
	update := rm.BGP.Update
	if eorKey, ok := update.IsEndOfRIB(); ok {
		m.markEoR(st, view, eorKey)
		return nil
	}
	return m.applyUpdate(st, view, rm.Peer, update)
}

func (m *Monitor) requirePeer(ph PeerHeader) (*peerState, error) {
	if ph.PeerType == PeerTypeLocRIB {
		key := ph.Key()
		st, ok := m.peers[key]
		if !ok {
			st = newPeerState(ph)
			m.peers[key] = st
		}
		return st, nil
	}
	st, ok := m.peers[ph.Key()]
	if !ok || !st.up {
		return nil, ErrPeerNotUp
	}
	return st, nil
}

func (m *Monitor) markEoR(st *peerState, view ViewType, key EoRKey) {
	if st.eor[view] == nil {
		st.eor[view] = map[EoRKey]bool{}
	}
	st.eor[view][key] = true
}

func (m *Monitor) applyUpdate(st *peerState, view ViewType, ph PeerHeader, u *UpdateMessage) error {
	if st.views[view] == nil {
		st.views[view] = map[RouteKey]*RouteEntry{}
	}
	table := st.views[view]
	for _, p := range u.Withdrawn {
		delete(table, routeKey(p))
	}
	if u.MPUnreach != nil {
		for _, p := range u.MPUnreach.Prefixes {
			delete(table, routeKey(p))
		}
	}
	announced := append(append([]Prefix{}, u.NLRI...), reachPrefixes(u)...)
	for _, p := range announced {
		table[routeKey(p)] = buildEntry(p, u, ph.Timestamp())
	}
	return nil
}

func reachPrefixes(u *UpdateMessage) []Prefix {
	if u.MPReach == nil {
		return nil
	}
	return u.MPReach.Prefixes
}

func buildEntry(p Prefix, u *UpdateMessage, observed time.Time) *RouteEntry {
	entry := &RouteEntry{Prefix: p, ObservedAt: observed, Attributes: u.Attrs}
	if lp, ok := u.LocalPref(); ok {
		value := lp
		entry.LocalPref = &value
	}
	if med, ok := u.MED(); ok {
		value := med
		entry.MED = &value
	}
	if comms, ok := u.Communities(); ok {
		entry.Communities = comms
	}
	if nh, ok := u.NextHop(); ok {
		entry.NextHop = nh
	}
	return entry
}

func (m *Monitor) handleStats(r *StatsReport) error {
	if err := m.requireSession(); err != nil {
		return err
	}
	st, err := m.requirePeer(r.Peer)
	if err != nil {
		return err
	}
	now := r.Peer.Timestamp()
	for _, c := range r.Counters {
		meta, ok := statMeta[c.Type]
		if !ok {
			return ErrInvalidStats
		}
		key := statKey{Type: c.Type, AFI: c.AFI, SAFI: c.SAFI}
		sample, ok := st.stats[key]
		if !ok {
			sample = &StatSample{Type: c.Type, AFI: c.AFI, SAFI: c.SAFI, Kind: meta.Kind}
			st.stats[key] = sample
		}
		sample.UpdatedAt = now
		sample.LastValue = sample.Value
		if meta.Kind == StatKindGauge {
			sample.Value = c.Value
			sample.Delta = 0
			sample.Reset = false
			continue
		}
		if c.Value < sample.Value {
			// Counter wrap or peer re-synchronization.
			sample.Reset = true
			sample.Delta = c.Value
		} else {
			sample.Reset = false
			sample.Delta = c.Value - sample.Value
		}
		sample.Value = c.Value
	}
	return nil
}
