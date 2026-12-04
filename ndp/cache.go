package ndp

import (
	"net"
	"sort"
	"sync"
	"time"
)

// Config controls cache limits, RFC timers and integration callbacks.
//
// A zero Config uses the RFC 4861 defaults. SendData is called for packets
// that can be transmitted immediately and for queued packets once resolution
// succeeds. SendSolicitation receives a complete NS description including the
// destination address and attempt number.
type Config struct {
	MaxPendingPackets int

	ReachableTime       time.Duration
	RetransTimer        time.Duration
	DelayFirstProbeTime time.Duration

	MaxMulticastSolicit int
	MaxUnicastSolicit   int

	Clock            Clock
	LocalLinkAddress net.HardwareAddr

	SendSolicitation func(NeighborSolicitation)
	SendData         func(target net.IP, linkLayerAddr net.HardwareAddr, packet []byte) error

	// OnDestinationUnreachable is called once for every buffered datagram
	// discarded when a multicast solicitation sequence fails. It is the
	// signal an IPv6 layer uses to emit ICMPv6 Destination Unreachable.
	OnDestinationUnreachable func(target net.IP, packet []byte)

	// OnNeighborUnreachable is called when a resolved neighbor is removed
	// after a failed unicast NUD probe sequence. There is normally no packet
	// left buffered at that point.
	OnNeighborUnreachable func(target net.IP)

	// OnRouterRemoved is called when an NA clears the Router flag on an entry
	// that was previously a default router.
	OnRouterRemoved func(target net.IP)
}

// NeighborInfo is an immutable snapshot of a cache entry.
type NeighborInfo struct {
	Target               net.IP
	State                State
	LinkLayerAddress     net.HardwareAddr
	IsRouter             bool
	PendingPackets       int
	PendingBytes         int
	DroppedPackets       uint64
	SolicitationAttempts int
	NextEvent            time.Time
	ReachableUntil       time.Time
}

// NeighborCache is a concurrency-safe RFC 4861 neighbor cache.
type NeighborCache struct {
	mu sync.Mutex

	cfg      Config
	entries  map[string]*cacheEntry
	routers  map[string]struct{}
	started  bool
	closed   bool
	stopCh   chan struct{}
	stopOnce sync.Once
}

// Cache is a short alias for NeighborCache.
type Cache = NeighborCache

type cacheEntry struct {
	target net.IP
	key    string

	state          State
	linkLayerAddr  net.HardwareAddr
	isRouter       bool
	pending        [][]byte
	droppedPackets uint64

	// solicitationAttempts counts the probes sent in the current sequence.
	solicitationAttempts int
	nextEvent            time.Time
	reachableUntil       time.Time
}

type actionKind uint8

const (
	actionSendSolicitation actionKind = iota
	actionSendData
	actionDestinationUnreachable
	actionNeighborUnreachable
	actionRouterRemoved
)

type cacheAction struct {
	kind    actionKind
	target  net.IP
	link    net.HardwareAddr
	packet  []byte
	solicit NeighborSolicitation
}

// New creates a neighbor cache. At most one Config is used; the variadic form
// permits both New() and New(cfg).
func New(configs ...Config) *NeighborCache {
	var cfg Config
	if len(configs) > 0 {
		cfg = configs[0]
	}
	return newCache(cfg)
}

// NewNeighborCache creates a neighbor cache. It is an alias for New.
func NewNeighborCache(configs ...Config) *NeighborCache {
	return New(configs...)
}

// NewCache creates a neighbor cache. It is an alias for New.
func NewCache(configs ...Config) *NeighborCache {
	return New(configs...)
}

func newCache(cfg Config) *NeighborCache {
	cfg = normalizeConfig(cfg)
	return &NeighborCache{
		cfg:     cfg,
		entries: make(map[string]*cacheEntry),
		routers: make(map[string]struct{}),
		stopCh:  make(chan struct{}),
	}
}

func normalizeConfig(cfg Config) Config {
	if cfg.MaxPendingPackets <= 0 {
		cfg.MaxPendingPackets = DefaultMaxPendingPackets
	}
	if cfg.ReachableTime <= 0 {
		cfg.ReachableTime = DefaultReachableTime
	}
	if cfg.RetransTimer <= 0 {
		cfg.RetransTimer = DefaultRetransTimer
	}
	if cfg.DelayFirstProbeTime <= 0 {
		cfg.DelayFirstProbeTime = DefaultDelayFirstProbeTime
	}
	if cfg.MaxMulticastSolicit <= 0 {
		cfg.MaxMulticastSolicit = DefaultMaxMulticastSolicit
	}
	if cfg.MaxUnicastSolicit <= 0 {
		cfg.MaxUnicastSolicit = DefaultMaxUnicastSolicit
	}
	if cfg.Clock == nil {
		cfg.Clock = realClock{}
	}
	cfg.LocalLinkAddress = cloneMAC(cfg.LocalLinkAddress)
	return cfg
}

// Start begins periodic timer processing using the supplied interval and
// returns a stop function. Callers that already have an event loop can omit
// Start and call Tick directly.
func (c *NeighborCache) Start(interval time.Duration) func() {
	if interval <= 0 {
		interval = 10 * time.Millisecond
	}

	c.mu.Lock()
	if c.closed || c.started {
		c.mu.Unlock()
		return func() {}
	}
	c.started = true
	c.mu.Unlock()

	ticker := time.NewTicker(interval)
	go func() {
		defer ticker.Stop()
		for {
			select {
			case <-ticker.C:
				c.Tick()
			case <-c.stopCh:
				return
			}
		}
	}()

	var once sync.Once
	return func() {
		once.Do(func() {
			c.Close()
		})
	}
}

// Close stops the optional background ticker. It is safe to call repeatedly.
func (c *NeighborCache) Close() {
	c.stopOnce.Do(func() {
		c.mu.Lock()
		c.closed = true
		c.mu.Unlock()
		close(c.stopCh)
	})
}

// Tick advances all timers to the clock's current time.
func (c *NeighborCache) Tick() {
	c.tickAt(c.cfg.Clock.Now())
}

// TickAt advances all timers to now. It is useful for callers that supply
// timestamps from an external packet/event loop.
func (c *NeighborCache) TickAt(now time.Time) {
	c.tickAt(now)
}

func (c *NeighborCache) tickAt(now time.Time) {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return
	}
	actions := c.processTimersLocked(now)
	c.mu.Unlock()
	c.apply(actions)
}

// Send transmits packet through SendData, or queues it while the target is
// INCOMPLETE. A STALE hit is sent immediately, as required by NUD, and moves
// to DELAY.
func (c *NeighborCache) Send(target net.IP, packet []byte) error {
	ip, err := ipv6Bytes(target)
	if err != nil {
		return err
	}
	if packet == nil {
		return ErrInvalidPayload
	}

	now := c.cfg.Clock.Now()
	key := ipKey(ip)

	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrCacheClosed
	}
	actions := c.processTimersLocked(now)
	entry := c.entries[key]
	if entry == nil {
		entry = c.createEntryLocked(ip, key, now)
		actions = append(actions, c.solicitationActionLocked(entry, false))
	}

	switch entry.state {
	case INCOMPLETE:
		c.enqueueLocked(entry, packet)
	default:
		actions = append(actions, c.pendingActionsLocked(entry)...)
		actions = append(actions, cacheAction{
			kind:   actionSendData,
			target: cloneIP(entry.target),
			link:   cloneMAC(entry.linkLayerAddr),
			packet: cloneBytes(packet),
		})
		if entry.state == STALE {
			entry.state = DELAY
			entry.nextEvent = now.Add(c.cfg.DelayFirstProbeTime)
			entry.reachableUntil = time.Time{}
		}
	}
	c.mu.Unlock()

	return c.apply(actions)
}

// Lookup returns a snapshot of an entry and advances timers first. The bool is
// false when no entry exists.
func (c *NeighborCache) Lookup(target net.IP) (NeighborInfo, bool) {
	ip, err := ipv6Bytes(target)
	if err != nil {
		return NeighborInfo{}, false
	}
	now := c.cfg.Clock.Now()
	key := ipKey(ip)

	c.mu.Lock()
	actions := c.processTimersLocked(now)
	entry := c.entries[key]
	info, ok := snapshotEntry(entry), entry != nil
	c.mu.Unlock()
	c.apply(actions)
	return info, ok
}

// State returns the current state for target.
func (c *NeighborCache) State(target net.IP) (State, bool) {
	info, ok := c.Lookup(target)
	return info.State, ok
}

// LinkLayerAddress returns the resolved link-layer address for target.
func (c *NeighborCache) LinkLayerAddress(target net.IP) (net.HardwareAddr, bool) {
	info, ok := c.Lookup(target)
	if !ok || !info.State.IsResolved() {
		return nil, false
	}
	return cloneMAC(info.LinkLayerAddress), true
}

// PendingCount returns the number of buffered datagrams for target.
func (c *NeighborCache) PendingCount(target net.IP) int {
	info, ok := c.Lookup(target)
	if !ok {
		return 0
	}
	return info.PendingPackets
}

// Entries returns a stable snapshot of all cache entries.
func (c *NeighborCache) Entries() []NeighborInfo {
	now := c.cfg.Clock.Now()
	c.mu.Lock()
	actions := c.processTimersLocked(now)
	result := make([]NeighborInfo, 0, len(c.entries))
	for _, entry := range c.entries {
		result = append(result, snapshotEntry(entry))
	}
	c.mu.Unlock()
	c.apply(actions)

	sort.Slice(result, func(i, j int) bool {
		return result[i].Target.String() < result[j].Target.String()
	})
	return result
}

// DefaultRouters returns the current default-router list learned from the R
// flag of Neighbor Advertisements.
func (c *NeighborCache) DefaultRouters() []net.IP {
	now := c.cfg.Clock.Now()
	c.mu.Lock()
	actions := c.processTimersLocked(now)
	result := make([]net.IP, 0, len(c.routers))
	for key := range c.routers {
		if entry := c.entries[key]; entry != nil && entry.isRouter {
			result = append(result, cloneIP(entry.target))
		}
	}
	c.mu.Unlock()
	c.apply(actions)

	sort.Slice(result, func(i, j int) bool {
		return result[i].String() < result[j].String()
	})
	return result
}

// IsDefaultRouter reports whether target is currently in the default-router
// list.
func (c *NeighborCache) IsDefaultRouter(target net.IP) bool {
	ip, err := ipv6Bytes(target)
	if err != nil {
		return false
	}
	key := ipKey(ip)

	c.mu.Lock()
	actions := c.processTimersLocked(c.cfg.Clock.Now())
	entry := c.entries[key]
	_, ok := c.routers[key]
	ok = ok && entry != nil && entry.isRouter
	c.mu.Unlock()
	c.apply(actions)
	return ok
}

// Delete removes an entry. Pending datagrams are reported as
// unreachable.
func (c *NeighborCache) Delete(target net.IP) bool {
	ip, err := ipv6Bytes(target)
	if err != nil {
		return false
	}
	key := ipKey(ip)

	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return false
	}
	actions := c.processTimersLocked(c.cfg.Clock.Now())
	entry := c.entries[key]
	if entry == nil {
		c.mu.Unlock()
		c.apply(actions)
		return false
	}
	actions = append(actions, c.deleteEntryLocked(entry, true, false)...)
	c.mu.Unlock()
	c.apply(actions)
	return true
}

// ReceiveNA applies an RFC 4861 Neighbor Advertisement to the cache.
func (c *NeighborCache) ReceiveNA(na NeighborAdvertisement) error {
	ip, err := ipv6Bytes(na.Target)
	if err != nil {
		return err
	}
	key := ipKey(ip)
	now := c.cfg.Clock.Now()

	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrCacheClosed
	}
	actions := c.processTimersLocked(now)
	entry := c.entries[key]
	hasTLLA := len(na.TargetLinkLayerAddress) > 0

	if entry == nil {
		// RFC 4861 section 7.2.5: a valid NA for a target with no cache
		// entry is silently discarded. In particular, this prevents an
		// unsolicited advertisement from creating or poisoning an entry.
		c.mu.Unlock()
		return c.apply(actions)
	}

	updateRouter := true
	switch entry.state {
	case INCOMPLETE:
		if hasTLLA {
			entry.linkLayerAddr = cloneMAC(na.TargetLinkLayerAddress)
			if na.Solicited {
				c.setReachableLocked(entry, now)
			} else {
				c.setStaleLocked(entry)
			}
			actions = append(actions, c.pendingActionsLocked(entry)...)
		} else {
			// The link layer has addresses, so an NA without a TLLA
			// option cannot resolve this entry and is discarded.
			updateRouter = false
		}
	default:
		actions = append(actions, c.updateResolvedLocked(entry, na, hasTLLA, now)...)
	}

	if updateRouter {
		actions = append(actions, c.updateRouterLocked(entry, na.Router)...)
	}
	c.mu.Unlock()
	return c.apply(actions)
}

// ReceiveNS learns from an incoming Neighbor Solicitation. Only the source
// address and Source Link-Layer Address option affect the cache. An
// unsolicited NS with that option refreshes the source entry in STALE state.
// DAD solicitations from :: are intentionally ignored.
func (c *NeighborCache) ReceiveNS(ns NeighborSolicitation) error {
	targetIP, err := ipv6Bytes(ns.Target)
	if err != nil {
		return err
	}
	_ = targetIP // target validation is useful even though only the source is cached.

	if ns.Source == nil || ns.Source.IsUnspecified() {
		return nil
	}
	source, err := ipv6Bytes(ns.Source)
	if err != nil {
		return err
	}
	if len(ns.SourceLinkLayerAddress) == 0 {
		return nil
	}

	key := ipKey(source)
	now := c.cfg.Clock.Now()

	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return ErrCacheClosed
	}
	actions := c.processTimersLocked(now)
	entry := c.entries[key]
	if entry == nil {
		entry = c.createEntryLocked(source, key, now)
		entry.state = STALE
		entry.solicitationAttempts = 0
		entry.nextEvent = time.Time{}
	} else {
		entry.linkLayerAddr = cloneMAC(ns.SourceLinkLayerAddress)
		c.setStaleLocked(entry)
	}
	entry.linkLayerAddr = cloneMAC(ns.SourceLinkLayerAddress)
	c.mu.Unlock()
	return c.apply(actions)
}

// ReachabilityConfirmed records an upper-layer forward-progress signal. If
// the entry is resolved, it moves to REACHABLE and restarts the
// REACHABLE_TIME timer.
func (c *NeighborCache) ReachabilityConfirmed(target net.IP) bool {
	ip, err := ipv6Bytes(target)
	if err != nil {
		return false
	}
	key := ipKey(ip)
	now := c.cfg.Clock.Now()

	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return false
	}
	actions := c.processTimersLocked(now)
	entry := c.entries[key]
	if entry == nil || !entry.state.IsResolved() {
		c.mu.Unlock()
		c.apply(actions)
		return false
	}
	c.setReachableLocked(entry, now)
	actions = append(actions, c.pendingActionsLocked(entry)...)
	c.mu.Unlock()
	c.apply(actions)
	return true
}

// ConfirmReachability is an alias for ReachabilityConfirmed.
func (c *NeighborCache) ConfirmReachability(target net.IP) bool {
	return c.ReachabilityConfirmed(target)
}

func (c *NeighborCache) createEntryLocked(ip net.IP, key string, now time.Time) *cacheEntry {
	entry := &cacheEntry{
		target:               cloneIP(ip),
		key:                  key,
		state:                INCOMPLETE,
		solicitationAttempts: 1,
		nextEvent:            now.Add(c.cfg.RetransTimer),
	}
	c.entries[key] = entry
	return entry
}

func (c *NeighborCache) enqueueLocked(entry *cacheEntry, packet []byte) {
	if len(entry.pending) >= c.cfg.MaxPendingPackets {
		drop := len(entry.pending) - c.cfg.MaxPendingPackets + 1
		entry.pending = entry.pending[drop:]
		entry.droppedPackets += uint64(drop)
	}
	entry.pending = append(entry.pending, cloneBytes(packet))
}

func (c *NeighborCache) pendingActionsLocked(entry *cacheEntry) []cacheAction {
	if len(entry.pending) == 0 {
		return nil
	}
	actions := make([]cacheAction, 0, len(entry.pending))
	for _, packet := range entry.pending {
		actions = append(actions, cacheAction{
			kind:   actionSendData,
			target: cloneIP(entry.target),
			link:   cloneMAC(entry.linkLayerAddr),
			packet: cloneBytes(packet),
		})
	}
	entry.pending = nil
	return actions
}

func (c *NeighborCache) solicitationActionLocked(entry *cacheEntry, unicast bool) cacheAction {
	destination := cloneIP(entry.target)
	if !unicast {
		destination = SolicitedNodeMulticast(entry.target)
	}
	ns := NeighborSolicitation{
		Target:                 cloneIP(entry.target),
		Destination:            destination,
		SourceLinkLayerAddress: cloneMAC(c.cfg.LocalLinkAddress),
		Unicast:                unicast,
		Attempt:                entry.solicitationAttempts,
	}
	return cacheAction{
		kind:    actionSendSolicitation,
		target:  cloneIP(entry.target),
		solicit: ns,
	}
}

func (c *NeighborCache) updateResolvedLocked(entry *cacheEntry, na NeighborAdvertisement, hasTLLA bool, now time.Time) []cacheAction {
	var actions []cacheAction

	if hasTLLA {
		same := equalMAC(entry.linkLayerAddr, na.TargetLinkLayerAddress)
		switch {
		case same:
			if na.Override {
				if na.Solicited {
					c.setReachableLocked(entry, now)
				} else {
					c.setStaleLocked(entry)
				}
			} else if na.Solicited {
				c.setReachableLocked(entry, now)
				actions = append(actions, c.pendingActionsLocked(entry)...)
			}

		case !na.Override:
			// Never let an advertisement without Override replace a
			// cached address. In REACHABLE state the contradictory
			// advertisement is enough reason to stop claiming
			// reachability.
			if entry.state == REACHABLE {
				c.setStaleLocked(entry)
			}

		default:
			entry.linkLayerAddr = cloneMAC(na.TargetLinkLayerAddress)
			if na.Solicited {
				c.setReachableLocked(entry, now)
				actions = append(actions, c.pendingActionsLocked(entry)...)
			} else {
				c.setStaleLocked(entry)
			}
		}
	} else {
		if na.Solicited {
			c.setReachableLocked(entry, now)
			actions = append(actions, c.pendingActionsLocked(entry)...)
		}
	}

	return actions
}

func (c *NeighborCache) setReachableLocked(entry *cacheEntry, now time.Time) {
	entry.state = REACHABLE
	entry.solicitationAttempts = 0
	entry.nextEvent = time.Time{}
	entry.reachableUntil = now.Add(c.cfg.ReachableTime)
}

func (c *NeighborCache) setStaleLocked(entry *cacheEntry) {
	entry.state = STALE
	entry.solicitationAttempts = 0
	entry.nextEvent = time.Time{}
	entry.reachableUntil = time.Time{}
}

func (c *NeighborCache) updateRouterLocked(entry *cacheEntry, router bool) []cacheAction {
	wasRouter := entry.isRouter
	entry.isRouter = router

	if router {
		c.routers[entry.key] = struct{}{}
		return nil
	}
	if !wasRouter {
		return nil
	}
	if _, ok := c.routers[entry.key]; ok {
		delete(c.routers, entry.key)
		return []cacheAction{{
			kind:   actionRouterRemoved,
			target: cloneIP(entry.target),
		}}
	}
	return nil
}

func (c *NeighborCache) processTimersLocked(now time.Time) []cacheAction {
	var actions []cacheAction

	for _, entry := range c.entries {
		switch entry.state {
		case REACHABLE:
			if !entry.reachableUntil.IsZero() && !now.Before(entry.reachableUntil) {
				c.setStaleLocked(entry)
			}

		case INCOMPLETE:
			for !now.Before(entry.nextEvent) {
				if entry.solicitationAttempts >= c.cfg.MaxMulticastSolicit {
					actions = append(actions, c.deleteEntryLocked(entry, true, false)...)
					break
				}
				entry.solicitationAttempts++
				entry.nextEvent = entry.nextEvent.Add(c.cfg.RetransTimer)
				actions = append(actions, c.solicitationActionLocked(entry, false))
			}

		case DELAY:
			if !now.Before(entry.nextEvent) {
				entry.state = PROBE
				entry.solicitationAttempts = 1
				entry.nextEvent = now.Add(c.cfg.RetransTimer)
				actions = append(actions, c.solicitationActionLocked(entry, true))
			}

		case PROBE:
			for !now.Before(entry.nextEvent) {
				if entry.solicitationAttempts >= c.cfg.MaxUnicastSolicit {
					actions = append(actions, c.deleteEntryLocked(entry, true, true)...)
					break
				}
				entry.solicitationAttempts++
				entry.nextEvent = entry.nextEvent.Add(c.cfg.RetransTimer)
				actions = append(actions, c.solicitationActionLocked(entry, true))
			}
		}
	}

	return actions
}

func (c *NeighborCache) deleteEntryLocked(entry *cacheEntry, reportPending, reportNeighbor bool) []cacheAction {
	var actions []cacheAction
	if reportPending {
		for _, packet := range entry.pending {
			actions = append(actions, cacheAction{
				kind:   actionDestinationUnreachable,
				target: cloneIP(entry.target),
				packet: cloneBytes(packet),
			})
		}
	}
	if reportNeighbor {
		actions = append(actions, cacheAction{
			kind:   actionNeighborUnreachable,
			target: cloneIP(entry.target),
		})
	}

	if _, ok := c.routers[entry.key]; ok {
		delete(c.routers, entry.key)
	}
	delete(c.entries, entry.key)
	return actions
}

func (c *NeighborCache) apply(actions []cacheAction) error {
	var firstErr error
	for _, action := range actions {
		switch action.kind {
		case actionSendSolicitation:
			if c.cfg.SendSolicitation != nil {
				c.cfg.SendSolicitation(action.solicit)
			}
		case actionSendData:
			if c.cfg.SendData != nil {
				if err := c.cfg.SendData(cloneIP(action.target), cloneMAC(action.link), action.packet); err != nil && firstErr == nil {
					firstErr = err
				}
			}
		case actionDestinationUnreachable:
			if c.cfg.OnDestinationUnreachable != nil {
				c.cfg.OnDestinationUnreachable(cloneIP(action.target), action.packet)
			}
		case actionNeighborUnreachable:
			if c.cfg.OnNeighborUnreachable != nil {
				c.cfg.OnNeighborUnreachable(cloneIP(action.target))
			}
		case actionRouterRemoved:
			if c.cfg.OnRouterRemoved != nil {
				c.cfg.OnRouterRemoved(cloneIP(action.target))
			}
		}
	}
	return firstErr
}

func snapshotEntry(entry *cacheEntry) NeighborInfo {
	if entry == nil {
		return NeighborInfo{}
	}
	pendingBytes := 0
	for _, packet := range entry.pending {
		pendingBytes += len(packet)
	}
	return NeighborInfo{
		Target:               cloneIP(entry.target),
		State:                entry.state,
		LinkLayerAddress:     cloneMAC(entry.linkLayerAddr),
		IsRouter:             entry.isRouter,
		PendingPackets:       len(entry.pending),
		PendingBytes:         pendingBytes,
		DroppedPackets:       entry.droppedPackets,
		SolicitationAttempts: entry.solicitationAttempts,
		NextEvent:            entry.nextEvent,
		ReachableUntil:       entry.reachableUntil,
	}
}

func ipKey(ip net.IP) string {
	return string(ip)
}

func cloneBytes(data []byte) []byte {
	if data == nil {
		return nil
	}
	out := make([]byte, len(data))
	copy(out, data)
	return out
}
