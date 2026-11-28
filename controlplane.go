package evpn

import (
	"fmt"
	"net/netip"
	"sort"
	"sync"
	"time"
)

// Config controls control-plane behavior. The zero value is usable and gets
// the defaults returned by DefaultConfig.
type Config struct {
	// MigrationWindow is the sliding window used for duplicate-MAC / flapping
	// detection. Defaults to 10 seconds.
	MigrationWindow time.Duration
	// MaxMigrations is N. A MAC freezes when more than N cross-VTEP
	// migrations are observed inside MigrationWindow. Defaults to 5.
	MaxMigrations int
	// DisableFlapDetection turns off automatic MAC freezing.
	DisableFlapDetection bool
	// DFAlgorithm is the default per-VLAN Designated Forwarder algorithm.
	DFAlgorithm DFAlgorithm
	// Now supplies a clock, primarily for deterministic tests.
	Now func() time.Time
}

// DefaultConfig returns the package defaults.
func DefaultConfig() Config {
	return Config{
		MigrationWindow: 10 * time.Second,
		MaxMigrations:   5,
		DFAlgorithm:     DFAlgorithmHRW,
		Now:             time.Now,
	}
}

func (c Config) normalized() Config {
	def := DefaultConfig()
	if c.MigrationWindow <= 0 {
		c.MigrationWindow = def.MigrationWindow
	}
	if c.MaxMigrations == 0 {
		c.MaxMigrations = def.MaxMigrations
	}
	if c.MaxMigrations < 0 {
		c.MaxMigrations = 0
		c.DisableFlapDetection = true
	}
	if c.DFAlgorithm == "" {
		c.DFAlgorithm = def.DFAlgorithm
	}
	if c.Now == nil {
		c.Now = def.Now
	}
	return c
}

// Option configures a ControlPlane.
type Option func(*Config)

// WithMigrationWindow sets the flapping-detection window.
func WithMigrationWindow(d time.Duration) Option {
	return func(c *Config) { c.MigrationWindow = d }
}

// WithMaxMigrations sets N for flapping detection. A MAC freezes when the
// number of cross-VTEP migrations in the window is strictly greater than n.
func WithMaxMigrations(n int) Option {
	return func(c *Config) { c.MaxMigrations = n }
}

// WithDFAlgorithm sets the default DF election algorithm.
func WithDFAlgorithm(a DFAlgorithm) Option {
	return func(c *Config) { c.DFAlgorithm = a }
}

// WithClock injects a clock.
func WithClock(now func() time.Time) Option {
	return func(c *Config) { c.Now = now }
}

// WithoutFlapDetection disables automatic MAC freezing.
func WithoutFlapDetection() Option {
	return func(c *Config) { c.DisableFlapDetection = true }
}

// EventKind classifies control-plane notifications.
type EventKind string

const (
	EventMigration      EventKind = "mac-migration"
	EventFreeze         EventKind = "mac-frozen"
	EventStickyConflict EventKind = "sticky-conflict"
	EventDuplicateMAC   EventKind = "duplicate-mac"
	EventMassWithdraw   EventKind = "mass-withdraw"
	EventUnfreeze       EventKind = "mac-unfrozen"
)

// Event is an informational control-plane notification. Events never drive
// forwarding state; the compiled tables are always derived from the RIB.
type Event struct {
	Kind    EventKind  `json:"kind"`
	Time    time.Time  `json:"time"`
	Message string     `json:"message"`
	Key     MACKey     `json:"key,omitempty"`
	ESI     ESI        `json:"esi,omitempty"`
	Origin  netip.Addr `json:"origin,omitempty"`
	Count   int        `json:"count,omitempty"`
}

// MassWithdraw records the single-shot withdrawal of every MAC path that
// pointed at a failed ESI attachment.
type MassWithdraw struct {
	ESI       ESI        `json:"esi"`
	Origin    netip.Addr `json:"origin"`
	VLAN      uint32     `json:"vlan,omitempty"`
	AllVLANs  bool       `json:"all_vlans,omitempty"`
	ADRouts   int        `json:"ad_routes"`
	Affected  []MACKey   `json:"affected,omitempty"`
	Withdrawn []Route    `json:"withdrawn,omitempty"`
	At        time.Time  `json:"at"`
}

// Count returns the number of MAC entries affected by the mass withdrawal.
func (m MassWithdraw) Count() int { return len(m.Affected) }

// PathCount returns the number of individual MAC route paths removed.
func (m MassWithdraw) PathCount() int { return len(m.Withdrawn) }

// MACPath is a stored MAC/IP advertisement together with its current
// arbitration state.
type MACPath struct {
	Route  `json:",inline"`
	Active bool `json:"active"`
}

// Result describes the effect of an advertisement or withdrawal.
type Result struct {
	Type         RouteType     `json:"type"`
	Key          MACKey        `json:"key,omitempty"`
	Changed      bool          `json:"changed"`
	Winner       *MACPath      `json:"winner,omitempty"`
	Active       []MACPath     `json:"active,omitempty"`
	Withdrawn    []Route       `json:"withdrawn,omitempty"`
	Frozen       bool          `json:"frozen,omitempty"`
	NewlyFrozen  bool          `json:"newly_frozen,omitempty"`
	Duplicate    bool          `json:"duplicate,omitempty"`
	Warning      string        `json:"warning,omitempty"`
	MassWithdraw *MassWithdraw `json:"mass_withdraw,omitempty"`
}

// Withdrawals returns the routes that the old owner must withdraw.
func (r Result) Withdrawals() []Route { return r.Withdrawn }

type adKey struct {
	ESI    ESI
	EthTag uint32
}

type macPathID struct {
	Origin netip.Addr
	IP     netip.Addr
}

type macState struct {
	key        MACKey
	paths      map[macPathID]*MACPath
	active     map[macPathID]bool
	winner     macPathID
	lastOrigin netip.Addr
	lastESI    ESI
	migrations []time.Time
	frozen     bool
	frozenAt   time.Time
	conflict   string
	duplicate  bool
	updated    time.Time
}

type vtepInfo struct {
	IP netip.Addr
}

// ControlPlane is a multi-VTEP EVPN control plane. It is safe for concurrent
// use. Advertise and Withdraw mutate the RIB; Compile derives forwarding
// state atomically from the current RIB.
type ControlPlane struct {
	mu     sync.RWMutex
	cfg    Config
	vteps  map[netip.Addr]*vtepInfo
	ads    map[netip.Addr]map[adKey]Route
	imets  map[netip.Addr]map[uint32]Route
	prefix map[netip.Addr]map[netip.Prefix]Route
	macs   map[MACKey]*macState
	events []Event
	masses []MassWithdraw
}

// NewControlPlane constructs a control plane. An optional Config overrides
// the defaults.
func NewControlPlane(configs ...Config) *ControlPlane {
	cfg := DefaultConfig()
	if len(configs) > 0 {
		cfg = configs[0].normalized()
	}
	return newControlPlane(cfg)
}

// New is an alias for NewControlPlane.
func New(configs ...Config) *ControlPlane { return NewControlPlane(configs...) }

// NewWithOptions constructs a control plane from functional options.
func NewWithOptions(opts ...Option) *ControlPlane {
	cfg := DefaultConfig()
	for _, opt := range opts {
		if opt != nil {
			opt(&cfg)
		}
	}
	return newControlPlane(cfg.normalized())
}

func newControlPlane(cfg Config) *ControlPlane {
	return &ControlPlane{
		cfg:    cfg,
		vteps:  make(map[netip.Addr]*vtepInfo),
		ads:    make(map[netip.Addr]map[adKey]Route),
		imets:  make(map[netip.Addr]map[uint32]Route),
		prefix: make(map[netip.Addr]map[netip.Prefix]Route),
		macs:   make(map[MACKey]*macState),
	}
}

func (cp *ControlPlane) now() time.Time { return cp.cfg.Now() }

// AddVTEP registers a VTEP. Advertising a route also auto-registers its
// origin, so explicit registration is optional.
func (cp *ControlPlane) AddVTEP(ip netip.Addr) error {
	ip = normalizeAddr(ip)
	if !ip.IsValid() {
		return fmt.Errorf("%w: invalid VTEP address", ErrInvalidRoute)
	}
	cp.mu.Lock()
	defer cp.mu.Unlock()
	cp.registerLocked(ip)
	return nil
}

// AddVTEPs registers several VTEPs.
func (cp *ControlPlane) AddVTEPs(ips ...netip.Addr) error {
	for _, ip := range ips {
		if err := cp.AddVTEP(ip); err != nil {
			return err
		}
	}
	return nil
}

// VTEPs returns the registered VTEPs in ascending order.
func (cp *ControlPlane) VTEPs() []netip.Addr {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	out := make([]netip.Addr, 0, len(cp.vteps))
	for ip := range cp.vteps {
		out = append(out, ip)
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Less(out[j]) })
	return out
}

func (cp *ControlPlane) registerLocked(ip netip.Addr) {
	ip = normalizeAddr(ip)
	if !ip.IsValid() {
		return
	}
	if _, ok := cp.vteps[ip]; !ok {
		cp.vteps[ip] = &vtepInfo{IP: ip}
	}
}

// AddRoute advertises a route into the control plane.
func (cp *ControlPlane) AddRoute(r Route) (Result, error) { return cp.Advertise(r) }

// Advertise inserts or replaces a route and recomputes arbitration.
func (cp *ControlPlane) Advertise(r Route) (Result, error) {
	if (r.Type == 0 || r.Type == RouteTypeMACIPAdvertisement) && r.Local && !r.MAC.IsZero() &&
		!r.Mobility.Present && r.Mobility.Seq == 0 {
		return cp.LearnLocal(r)
	}
	r, err := r.Normalize()
	if err != nil {
		return Result{}, err
	}
	cp.mu.Lock()
	defer cp.mu.Unlock()
	cp.registerLocked(r.Origin)
	now := cp.now()

	if r.IsMassWithdraw() {
		m := cp.withdrawESILocked(r.ESI, r.Origin, nil, now)
		res := Result{
			Type:         r.Type,
			Changed:      m.Count() > 0 || m.ADRouts > 0,
			MassWithdraw: &m,
		}
		return res, nil
	}

	switch r.Type {
	case RouteTypeEthernetAutoDiscovery:
		ads := cp.ads[r.Origin]
		if ads == nil {
			ads = make(map[adKey]Route)
			cp.ads[r.Origin] = ads
		}
		ads[adKey{ESI: r.ESI, EthTag: r.EthTag}] = r
		return Result{Type: r.Type, Changed: true}, nil
	case RouteTypeMACIPAdvertisement:
		return cp.advertiseMACLocked(r, now), nil
	case RouteTypeInclusiveMulticast:
		imets := cp.imets[r.Origin]
		if imets == nil {
			imets = make(map[uint32]Route)
			cp.imets[r.Origin] = imets
		}
		imets[r.EthTag] = r
		return Result{Type: r.Type, Changed: true}, nil
	case RouteTypeIPPrefix:
		prefixes := cp.prefix[r.Origin]
		if prefixes == nil {
			prefixes = make(map[netip.Prefix]Route)
			cp.prefix[r.Origin] = prefixes
		}
		prefixes[r.Prefix] = r
		return Result{Type: r.Type, Changed: true}, nil
	default:
		return Result{}, fmt.Errorf("%w: %d", ErrUnsupportedRouteType, uint8(r.Type))
	}
}

func (cp *ControlPlane) advertiseMACLocked(r Route, now time.Time) Result {
	key := MACKey{VLAN: r.EthTag, MAC: r.MAC}
	ms := cp.macs[key]
	if ms == nil {
		ms = &macState{
			key:    key,
			paths:  make(map[macPathID]*MACPath),
			active: make(map[macPathID]bool),
		}
		cp.macs[key] = ms
	}
	id := macPathID{Origin: r.Origin, IP: normalizeAddr(r.IP)}
	if old, ok := ms.paths[id]; ok {
		// The sequence number is monotonic per origin. Ignore a stale
		// re-advertisement that tries to move it backwards.
		if old.Mobility.Present && r.Mobility.Present && r.Mobility.Seq < old.Mobility.Seq {
			return cp.recomputeMACLocked(ms, now, true)
		}
		// A static/sticky local assignment is not cleared by a non-sticky
		// re-advertisement from the same origin.
		if old.Mobility.Sticky && !r.Mobility.Sticky {
			r.Mobility.Sticky = true
			r.Mobility.Present = true
			if old.Mobility.Seq > r.Mobility.Seq {
				r.Mobility.Seq = old.Mobility.Seq
			}
		}
	}
	path := &MACPath{Route: r}
	ms.paths[id] = path
	ms.updated = now
	res := cp.recomputeMACLocked(ms, now, true)
	if !res.Frozen {
		res.Changed = true
	}
	return res
}

// LearnLocal implements local MAC learning on a VTEP. If the advertisement
// does not carry an explicit MAC Mobility community, the sequence number is
// chosen automatically: +1 for a cross-ESI/VM move, unchanged for a partner
// on the same non-zero ESI. A sticky moving MAC is also made monotonic.
func (cp *ControlPlane) LearnLocal(r Route) (Result, error) {
	if r.Type == 0 && !r.MAC.IsZero() {
		r.Type = RouteTypeMACIPAdvertisement
	}
	if r.Type != RouteTypeMACIPAdvertisement {
		return Result{}, fmt.Errorf("%w: local learning requires a type-2 route", ErrInvalidRoute)
	}
	r.Local = true
	r, err := r.Normalize()
	if err != nil {
		return Result{}, err
	}

	cp.mu.Lock()
	defer cp.mu.Unlock()
	cp.registerLocked(r.Origin)
	now := cp.now()
	key := MACKey{VLAN: r.EthTag, MAC: r.MAC}
	ms := cp.macs[key]
	if ms == nil {
		ms = &macState{
			key:    key,
			paths:  make(map[macPathID]*MACPath),
			active: make(map[macPathID]bool),
		}
		cp.macs[key] = ms
	}
	if ms.frozen {
		return Result{Type: r.Type, Key: key, Frozen: true, Changed: false}, nil
	}
	if !r.Mobility.Present && r.Mobility.Seq == 0 {
		maxSeq := uint32(0)
		sameESIPartner := false
		otherOrigin := false
		for _, p := range ms.paths {
			if p.Mobility.Seq > maxSeq {
				maxSeq = p.Mobility.Seq
			}
			if p.Origin != r.Origin {
				otherOrigin = true
			}
			if !r.ESI.IsZero() && p.ESI == r.ESI && p.Origin != r.Origin {
				sameESIPartner = true
			}
		}
		switch {
		case sameESIPartner:
			r.Mobility.Seq = maxSeq
		case otherOrigin:
			r.Mobility.Seq = maxSeq + 1
		default:
			r.Mobility.Seq = maxSeq
		}
		r.Mobility.Present = r.Mobility.Seq > 0 || r.Mobility.Sticky
	}

	id := macPathID{Origin: r.Origin, IP: normalizeAddr(r.IP)}
	if old, ok := ms.paths[id]; ok {
		if old.Mobility.Present && r.Mobility.Present && r.Mobility.Seq < old.Mobility.Seq {
			res := cp.recomputeMACLocked(ms, now, true)
			res.Type = RouteTypeMACIPAdvertisement
			return res, nil
		}
		if old.Mobility.Sticky && !r.Mobility.Sticky {
			r.Mobility.Sticky = true
			r.Mobility.Present = true
			if old.Mobility.Seq > r.Mobility.Seq {
				r.Mobility.Seq = old.Mobility.Seq
			}
		}
	}
	ms.paths[id] = &MACPath{Route: r}
	ms.updated = now
	res := cp.recomputeMACLocked(ms, now, true)
	res.Type = RouteTypeMACIPAdvertisement
	return res, nil
}

// Originate is an alias for LearnLocal.
func (cp *ControlPlane) Originate(r Route) (Result, error) { return cp.LearnLocal(r) }

// WithdrawRoute removes the route selected by r. For a type-1 per-ES route
// (Ethernet Tag 0) or a mass-withdraw marker it performs the one-shot ESI
// mass withdrawal and failover to surviving all-active partners.
func (cp *ControlPlane) WithdrawRoute(r Route) Result {
	origin := r.AdvertisingVTEP()
	if !origin.IsValid() {
		return Result{}
	}
	cp.mu.Lock()
	defer cp.mu.Unlock()
	now := cp.now()

	switch r.Type {
	case RouteTypeEthernetAutoDiscovery:
		var m MassWithdraw
		switch {
		case r.EthTag == MassWithdrawEthernetTag || r.EthTag == PerESEthernetTag:
			m = cp.withdrawESILocked(r.ESI, origin, nil, now)
		default:
			vlan := r.EthTag
			m = cp.withdrawESILocked(r.ESI, origin, &vlan, now)
		}
		return Result{
			Type:         r.Type,
			Changed:      m.Count() > 0 || m.ADRouts > 0,
			MassWithdraw: &m,
		}
	case RouteTypeMACIPAdvertisement:
		key := MACKey{VLAN: r.EthTag, MAC: r.MAC}
		ms := cp.macs[key]
		if ms == nil {
			return Result{Type: r.Type, Key: key}
		}
		removed := make([]Route, 0, 1)
		if !r.IP.IsValid() {
			for id, p := range ms.paths {
				if p.Origin == origin {
					delete(ms.paths, id)
					removed = append(removed, p.Route)
				}
			}
		} else {
			id := macPathID{Origin: origin, IP: normalizeAddr(r.IP)}
			if p, ok := ms.paths[id]; ok {
				delete(ms.paths, id)
				removed = append(removed, p.Route)
			}
		}
		if len(removed) == 0 {
			return Result{Type: r.Type, Key: key}
		}
		res := cp.recomputeMACLocked(ms, now, false)
		res.Withdrawn = append(res.Withdrawn, removed...)
		res.Changed = true
		return res
	case RouteTypeInclusiveMulticast:
		if imets := cp.imets[origin]; imets != nil {
			delete(imets, r.EthTag)
			if len(imets) == 0 {
				delete(cp.imets, origin)
			}
		}
		return Result{Type: r.Type, Changed: true}
	case RouteTypeIPPrefix:
		if prefixes := cp.prefix[origin]; prefixes != nil {
			delete(prefixes, PrefixOf(r.Prefix))
			if len(prefixes) == 0 {
				delete(cp.prefix, origin)
			}
		}
		return Result{Type: r.Type, Changed: true}
	default:
		return Result{Type: r.Type}
	}
}

// Withdraw removes the route selected by r.
func (cp *ControlPlane) Withdraw(r Route) Result { return cp.WithdrawRoute(r) }

// WithdrawESI withdraws every type-1 and type-2 route for esi learned from
// origin. The operation is atomic: forwarding state switches to surviving
// all-active partners in one recompilation, without per-MAC withdrawals.
func (cp *ControlPlane) WithdrawESI(esi ESI, origin netip.Addr) MassWithdraw {
	origin = normalizeAddr(origin)
	cp.mu.Lock()
	defer cp.mu.Unlock()
	return cp.withdrawESILocked(esi, origin, nil, cp.now())
}

// WithdrawMass is an alias for WithdrawESI.
func (cp *ControlPlane) WithdrawMass(esi ESI, origin netip.Addr) MassWithdraw {
	return cp.WithdrawESI(esi, origin)
}

// WithdrawESIForVLAN withdraws a per-EVI Ethernet A-D route and the MAC
// paths for that VLAN only, leaving other VLANs on the segment untouched.
func (cp *ControlPlane) WithdrawESIForVLAN(esi ESI, origin netip.Addr, vlan uint32) MassWithdraw {
	origin = normalizeAddr(origin)
	cp.mu.Lock()
	defer cp.mu.Unlock()
	return cp.withdrawESILocked(esi, origin, &vlan, cp.now())
}

// WithdrawMAC removes all advertisements for a MAC from one VTEP.
func (cp *ControlPlane) WithdrawMAC(vlan uint32, mac MAC, origin netip.Addr) Result {
	origin = normalizeAddr(origin)
	cp.mu.Lock()
	defer cp.mu.Unlock()
	key := MACKey{VLAN: vlan, MAC: mac}
	ms := cp.macs[key]
	if ms == nil {
		return Result{Type: RouteTypeMACIPAdvertisement, Key: key}
	}
	var removed []Route
	for id, p := range ms.paths {
		if p.Origin == origin {
			delete(ms.paths, id)
			removed = append(removed, p.Route)
		}
	}
	if len(removed) == 0 {
		return Result{Type: RouteTypeMACIPAdvertisement, Key: key}
	}
	res := cp.recomputeMACLocked(ms, cp.now(), false)
	res.Withdrawn = append(res.Withdrawn, removed...)
	res.Changed = true
	return res
}

// WithdrawOrigin removes every route owned by a VTEP (PE failure).
func (cp *ControlPlane) WithdrawOrigin(origin netip.Addr) MassWithdraw {
	origin = normalizeAddr(origin)
	cp.mu.Lock()
	defer cp.mu.Unlock()
	now := cp.now()
	m := MassWithdraw{Origin: origin, AllVLANs: true, At: now}

	if ads := cp.ads[origin]; ads != nil {
		m.ADRouts = len(ads)
		delete(cp.ads, origin)
	}
	delete(cp.imets, origin)
	delete(cp.prefix, origin)

	affected := make(map[MACKey]struct{})
	for key, ms := range cp.macs {
		removed := false
		for id, p := range ms.paths {
			if p.Origin == origin {
				delete(ms.paths, id)
				m.Withdrawn = append(m.Withdrawn, p.Route)
				removed = true
			}
		}
		if removed {
			affected[key] = struct{}{}
			res := cp.recomputeMACLocked(ms, now, false)
			m.Withdrawn = append(m.Withdrawn, res.Withdrawn...)
		}
	}
	m.Affected = sortedMACKeys(affected)
	if len(m.Affected) > 0 || m.ADRouts > 0 {
		cp.events = append(cp.events, Event{
			Kind:    EventMassWithdraw,
			Time:    now,
			ESI:     ESI{},
			Origin:  origin,
			Count:   len(m.Affected),
			Message: fmt.Sprintf("VTEP %s withdrew %d MAC entries", origin, len(m.Affected)),
		})
		cp.masses = append(cp.masses, m)
	}
	return m
}

func (cp *ControlPlane) withdrawESILocked(esi ESI, origin netip.Addr, vlan *uint32, now time.Time) MassWithdraw {
	m := MassWithdraw{ESI: esi, Origin: origin, AllVLANs: vlan == nil, At: now}
	if vlan != nil {
		m.VLAN = *vlan
	}
	if ads := cp.ads[origin]; ads != nil {
		for key := range ads {
			if key.ESI != esi {
				continue
			}
			if vlan != nil && key.EthTag != *vlan {
				continue
			}
			delete(ads, key)
			m.ADRouts++
		}
		if len(ads) == 0 {
			delete(cp.ads, origin)
		}
	}

	affected := make(map[MACKey]struct{})
	for key, ms := range cp.macs {
		if vlan != nil && key.VLAN != *vlan {
			continue
		}
		removed := false
		for id, p := range ms.paths {
			if p.Origin == origin && p.ESI == esi {
				delete(ms.paths, id)
				m.Withdrawn = append(m.Withdrawn, p.Route)
				removed = true
			}
		}
		if removed {
			affected[key] = struct{}{}
			res := cp.recomputeMACLocked(ms, now, false)
			m.Withdrawn = append(m.Withdrawn, res.Withdrawn...)
		}
	}
	m.Affected = sortedMACKeys(affected)
	if len(m.Affected) > 0 || m.ADRouts > 0 {
		scope := "all VLANs"
		if vlan != nil {
			scope = fmt.Sprintf("VLAN %d", *vlan)
		}
		cp.events = append(cp.events, Event{
			Kind:   EventMassWithdraw,
			Time:   now,
			ESI:    esi,
			Origin: origin,
			Count:  len(m.Affected),
			Message: fmt.Sprintf("ESI %s on %s withdrew %d MAC entries (%s)",
				esi, origin, len(m.Affected), scope),
		})
		cp.masses = append(cp.masses, m)
	}
	return m
}

func (cp *ControlPlane) recomputeMACLocked(ms *macState, now time.Time, countMigration bool) Result {
	res := Result{Type: RouteTypeMACIPAdvertisement, Key: ms.key, Frozen: ms.frozen}
	if ms.frozen {
		res.Changed = len(ms.active) > 0
		ms.active = make(map[macPathID]bool)
		ms.winner = macPathID{}
		return res
	}

	prevActive := cloneIDSet(ms.active)
	var active map[macPathID]bool
	var winnerID macPathID
	var winnerESI ESI
	var duplicate bool
	var withdrawn []Route

	if len(ms.paths) == 0 {
		ms.active = make(map[macPathID]bool)
		ms.winner = macPathID{}
		ms.lastOrigin = netip.Addr{}
		ms.lastESI = ESI{}
		ms.duplicate = false
		ms.conflict = ""
		res.Changed = len(prevActive) != 0
		return res
	}

	var stickyPaths []*MACPath
	for _, p := range ms.paths {
		if p.Mobility.Sticky {
			stickyPaths = append(stickyPaths, p)
		}
	}

	if len(stickyPaths) > 0 {
		origins := make(map[netip.Addr]struct{})
		for _, p := range stickyPaths {
			origins[p.Origin] = struct{}{}
		}
		if len(origins) > 1 {
			sig := stickySignature(stickyPaths)
			if sig != ms.conflict {
				ms.conflict = sig
				res.Warning = fmt.Sprintf("sticky MAC %s advertised by multiple VTEPs: %s", ms.key, sig)
				cp.events = append(cp.events, Event{
					Kind:    EventStickyConflict,
					Time:    now,
					Key:     ms.key,
					Count:   len(origins),
					Message: res.Warning,
				})
			}
		} else {
			ms.conflict = ""
		}
		best := stickyPaths[0]
		for _, p := range stickyPaths[1:] {
			if betterPath(p, best) {
				best = p
			}
		}
		winnerID = pathID(best)
		winnerESI = best.ESI
		active = make(map[macPathID]bool)
		for id, p := range ms.paths {
			if winnerESI.IsZero() {
				if p.Origin == best.Origin {
					active[id] = true
				}
			} else if p.ESI == winnerESI {
				active[id] = true
			}
		}
	} else {
		maxSeq := uint32(0)
		for _, p := range ms.paths {
			if p.Mobility.Seq > maxSeq {
				maxSeq = p.Mobility.Seq
			}
		}
		var candidates []*MACPath
		for _, p := range ms.paths {
			if p.Mobility.Seq == maxSeq {
				candidates = append(candidates, p)
			}
		}
		best := candidates[0]
		for _, p := range candidates[1:] {
			if betterPath(p, best) {
				best = p
			}
		}
		winnerID = pathID(best)
		winnerESI = best.ESI
		active = make(map[macPathID]bool)
		for id, p := range ms.paths {
			if winnerESI.IsZero() {
				if p.Origin == best.Origin {
					active[id] = true
				}
			} else if p.ESI == winnerESI {
				active[id] = true
			}
		}
		duplicate = duplicateAcrossESI(candidates)

		for id, p := range ms.paths {
			if active[id] {
				continue
			}
			// Two zero-ESI advertisements from different VTEPs are
			// different single-homed segments, so the loser is superseded
			// just like a cross-ESI move.
			if p.ESI != winnerESI || (winnerESI.IsZero() && p.Origin != best.Origin) {
				withdrawn = append(withdrawn, p.Route)
				delete(ms.paths, id)
			}
		}
	}

	if len(ms.paths) == 0 {
		ms.active = make(map[macPathID]bool)
		ms.winner = macPathID{}
		ms.lastOrigin = netip.Addr{}
		ms.lastESI = ESI{}
		ms.duplicate = false
		ms.conflict = ""
		res.Changed = len(prevActive) != 0 || len(withdrawn) > 0
		res.Withdrawn = append(res.Withdrawn, withdrawn...)
		return res
	}

	representative := winnerID.Origin
	if !winnerESI.IsZero() {
		for id := range active {
			if !representative.IsValid() || id.Origin.Less(representative) {
				representative = id.Origin
			}
		}
	}

	if duplicate != ms.duplicate {
		ms.duplicate = duplicate
		if duplicate {
			msg := fmt.Sprintf("duplicate MAC %s detected across ESIs on the same sequence", ms.key)
			if res.Warning == "" {
				res.Warning = msg
			}
			cp.events = append(cp.events, Event{
				Kind:    EventDuplicateMAC,
				Time:    now,
				Key:     ms.key,
				Message: msg,
			})
		}
	}

	if countMigration && representative.IsValid() && ms.lastOrigin.IsValid() && representative != ms.lastOrigin {
		// A move between two VTEPs attached to the same non-zero ESI is
		// all-active partner synchronization, not a VM migration.
		sameESIPartner := !winnerESI.IsZero() && winnerESI == ms.lastESI
		if !sameESIPartner {
			ms.migrations = append(ms.migrations, now)
			cp.events = append(cp.events, Event{
				Kind:    EventMigration,
				Time:    now,
				Key:     ms.key,
				Origin:  representative,
				ESI:     winnerESI,
				Message: fmt.Sprintf("MAC %s moved to %s (esi=%s, seq=%d)", ms.key, representative, winnerESI, maxSeqOf(ms)),
			})
		}
	}
	ms.lastOrigin = representative
	ms.lastESI = winnerESI
	ms.migrations = pruneTimes(ms.migrations, now, cp.cfg.MigrationWindow)

	if countMigration && !cp.cfg.DisableFlapDetection && len(ms.migrations) > cp.cfg.MaxMigrations {
		ms.frozen = true
		ms.frozenAt = now
		ms.active = make(map[macPathID]bool)
		ms.winner = macPathID{}
		ms.lastOrigin = netip.Addr{}
		ms.lastESI = ESI{}
		ms.duplicate = false
		res.Frozen = true
		res.NewlyFrozen = true
		res.Changed = true
		res.Winner = nil
		res.Active = nil
		res.Withdrawn = append(res.Withdrawn, withdrawn...)
		res.Warning = fmt.Sprintf("MAC %s frozen after %d migrations in %s",
			ms.key, len(ms.migrations), cp.cfg.MigrationWindow)
		cp.events = append(cp.events, Event{
			Kind:    EventFreeze,
			Time:    now,
			Key:     ms.key,
			Count:   len(ms.migrations),
			Message: res.Warning,
		})
		return res
	}

	ms.active = active
	ms.winner = winnerID
	ms.updated = now
	res.Changed = !sameIDSet(prevActive, active) || len(withdrawn) > 0
	res.Withdrawn = append(res.Withdrawn, withdrawn...)
	res.Active = cp.activePathsLocked(ms)
	if len(res.Active) > 0 {
		winner := res.Active[0]
		for _, p := range res.Active[1:] {
			if pathID(&p) == winnerID {
				winner = p
				break
			}
		}
		if pathID(&winner) != winnerID {
			for _, p := range res.Active {
				if p.Origin == winnerID.Origin && normalizeAddr(p.IP) == winnerID.IP {
					winner = p
					break
				}
			}
		}
		res.Winner = &winner
	}
	return res
}

func cloneIDSet(in map[macPathID]bool) map[macPathID]bool {
	out := make(map[macPathID]bool, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}

func sameIDSet(a, b map[macPathID]bool) bool {
	if len(a) != len(b) {
		return false
	}
	for k := range a {
		if !b[k] {
			return false
		}
	}
	return true
}

func pathID(p *MACPath) macPathID {
	return macPathID{Origin: p.Origin, IP: normalizeAddr(p.IP)}
}

func betterPath(a, b *MACPath) bool {
	if a.Mobility.Sticky != b.Mobility.Sticky {
		return a.Mobility.Sticky
	}
	if a.Mobility.Seq != b.Mobility.Seq {
		return a.Mobility.Seq > b.Mobility.Seq
	}
	if a.Origin != b.Origin {
		return a.Origin.Less(b.Origin)
	}
	if a.IP != b.IP {
		if !a.IP.IsValid() {
			return true
		}
		if !b.IP.IsValid() {
			return false
		}
		return a.IP.Less(b.IP)
	}
	return a.ESI.String() < b.ESI.String()
}

func duplicateAcrossESI(paths []*MACPath) bool {
	if len(paths) < 2 {
		return false
	}
	first := paths[0]
	for _, p := range paths[1:] {
		if p.ESI != first.ESI {
			return true
		}
		// Two single-homed advertisements with ESI 0 are on different
		// "segments" even though both encode the same zero ESI.
		if first.ESI.IsZero() && p.Origin != first.Origin {
			return true
		}
	}
	return false
}

func stickySignature(paths []*MACPath) string {
	origins := make([]netip.Addr, 0, len(paths))
	seen := make(map[netip.Addr]bool)
	for _, p := range paths {
		if !seen[p.Origin] {
			seen[p.Origin] = true
			origins = append(origins, p.Origin)
		}
	}
	sort.Slice(origins, func(i, j int) bool { return origins[i].Less(origins[j]) })
	out := ""
	for i, o := range origins {
		if i > 0 {
			out += ","
		}
		out += o.String()
	}
	return out
}

func maxSeqOf(ms *macState) uint32 {
	var max uint32
	for _, p := range ms.paths {
		if p.Mobility.Seq > max {
			max = p.Mobility.Seq
		}
	}
	return max
}

func pruneTimes(times []time.Time, now time.Time, window time.Duration) []time.Time {
	out := times[:0]
	for _, t := range times {
		if now.Sub(t) <= window {
			out = append(out, t)
		}
	}
	return out
}

func sortedMACKeys(set map[MACKey]struct{}) []MACKey {
	out := make([]MACKey, 0, len(set))
	for key := range set {
		out = append(out, key)
	}
	sortMACKeys(out)
	return out
}

func sortMACKeys(keys []MACKey) {
	sort.Slice(keys, func(i, j int) bool {
		if keys[i].VLAN != keys[j].VLAN {
			return keys[i].VLAN < keys[j].VLAN
		}
		return macLess(keys[i].MAC, keys[j].MAC)
	})
}

func macLess(a, b MAC) bool {
	for i := range a {
		if a[i] != b[i] {
			return a[i] < b[i]
		}
	}
	return false
}

func (cp *ControlPlane) activePathsLocked(ms *macState) []MACPath {
	out := make([]MACPath, 0, len(ms.active))
	for id, p := range ms.paths {
		if !ms.active[id] {
			continue
		}
		path := *p
		path.Active = true
		out = append(out, path)
	}
	sort.Slice(out, func(i, j int) bool {
		if out[i].Origin != out[j].Origin {
			return out[i].Origin.Less(out[j].Origin)
		}
		if out[i].IP != out[j].IP {
			if !out[i].IP.IsValid() {
				return true
			}
			if !out[j].IP.IsValid() {
				return false
			}
			return out[i].IP.Less(out[j].IP)
		}
		return out[i].ESI.String() < out[j].ESI.String()
	})
	return out
}

// BestPath returns the primary active path for a MAC.
func (cp *ControlPlane) BestPath(vlan uint32, mac MAC) (MACPath, bool) {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	if ms == nil || ms.frozen {
		return MACPath{}, false
	}
	p := ms.paths[ms.winner]
	if p == nil {
		return MACPath{}, false
	}
	out := *p
	out.Active = true
	return out, true
}

// ActivePaths returns every active ECMP path for a MAC.
func (cp *ControlPlane) ActivePaths(vlan uint32, mac MAC) []MACPath {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	if ms == nil {
		return nil
	}
	return cp.activePathsLocked(ms)
}

// IsFrozen reports whether a MAC is frozen.
func (cp *ControlPlane) IsFrozen(vlan uint32, mac MAC) bool {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	return ms != nil && ms.frozen
}

// FrozenMACs returns frozen MAC keys in deterministic order.
func (cp *ControlPlane) FrozenMACs() []MACKey {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	set := make(map[MACKey]struct{})
	for key, ms := range cp.macs {
		if ms.frozen {
			set[key] = struct{}{}
		}
	}
	return sortedMACKeys(set)
}

// Unfreeze clears a freeze and the migration history for a MAC.
func (cp *ControlPlane) Unfreeze(vlan uint32, mac MAC) bool {
	cp.mu.Lock()
	defer cp.mu.Unlock()
	key := MACKey{VLAN: vlan, MAC: mac}
	ms := cp.macs[key]
	if ms == nil || !ms.frozen {
		return false
	}
	ms.frozen = false
	ms.frozenAt = time.Time{}
	ms.migrations = nil
	ms.duplicate = false
	ms.conflict = ""
	cp.events = append(cp.events, Event{
		Kind:    EventUnfreeze,
		Time:    cp.now(),
		Key:     key,
		Message: fmt.Sprintf("MAC %s unfrozen", key),
	})
	cp.recomputeMACLocked(ms, cp.now(), false)
	return true
}

// Migrations returns the number of cross-VTEP migrations inside the current
// window.
func (cp *ControlPlane) Migrations(vlan uint32, mac MAC) int {
	cp.mu.Lock()
	defer cp.mu.Unlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	if ms == nil {
		return 0
	}
	ms.migrations = pruneTimes(ms.migrations, cp.now(), cp.cfg.MigrationWindow)
	return len(ms.migrations)
}

// IsDuplicate reports whether a MAC currently has equal-sequence
// advertisements from more than one ESI.
func (cp *ControlPlane) IsDuplicate(vlan uint32, mac MAC) bool {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	ms := cp.macs[MACKey{VLAN: vlan, MAC: mac}]
	return ms != nil && ms.duplicate
}

// DuplicateMACs returns all MACs currently flagged as duplicate.
func (cp *ControlPlane) DuplicateMACs() []MACKey {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	set := make(map[MACKey]struct{})
	for key, ms := range cp.macs {
		if ms.duplicate {
			set[key] = struct{}{}
		}
	}
	return sortedMACKeys(set)
}

// MigrationCount is an alias for Migrations.
func (cp *ControlPlane) MigrationCount(vlan uint32, mac MAC) int {
	return cp.Migrations(vlan, mac)
}

// Routes returns all learned routes in deterministic order. Superseded
// cross-ESI paths are removed when a newer path wins, so this is the current
// Adj-RIB-In view.
func (cp *ControlPlane) Routes() []Route {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	var out []Route
	for _, ads := range cp.ads {
		for _, r := range ads {
			out = append(out, r)
		}
	}
	for _, ms := range cp.macs {
		for _, p := range ms.paths {
			out = append(out, p.Route)
		}
	}
	for _, imets := range cp.imets {
		for _, r := range imets {
			out = append(out, r)
		}
	}
	for _, prefixes := range cp.prefix {
		for _, r := range prefixes {
			out = append(out, r)
		}
	}
	sortRoutes(out)
	return out
}

// RoutesForVTEP returns the routes originated by one VTEP.
func (cp *ControlPlane) RoutesForVTEP(origin netip.Addr) []Route {
	origin = normalizeAddr(origin)
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	var out []Route
	for _, r := range cp.ads[origin] {
		out = append(out, r)
	}
	for _, ms := range cp.macs {
		for _, p := range ms.paths {
			if p.Origin == origin {
				out = append(out, p.Route)
			}
		}
	}
	for _, r := range cp.imets[origin] {
		out = append(out, r)
	}
	for _, r := range cp.prefix[origin] {
		out = append(out, r)
	}
	sortRoutes(out)
	return out
}

func sortRoutes(routes []Route) {
	sort.Slice(routes, func(i, j int) bool {
		a, b := routes[i], routes[j]
		if a.Type != b.Type {
			return a.Type < b.Type
		}
		if a.AdvertisingVTEP() != b.AdvertisingVTEP() {
			return a.AdvertisingVTEP().Less(b.AdvertisingVTEP())
		}
		if a.EthTag != b.EthTag {
			return a.EthTag < b.EthTag
		}
		if a.MAC != b.MAC {
			return macLess(a.MAC, b.MAC)
		}
		if a.IP != b.IP {
			if !a.IP.IsValid() {
				return true
			}
			if !b.IP.IsValid() {
				return false
			}
			return a.IP.Less(b.IP)
		}
		return a.Prefix.String() < b.Prefix.String()
	})
}

// Events returns a copy of the control-plane event log.
func (cp *ControlPlane) Events() []Event {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	return append([]Event(nil), cp.events...)
}

// Warnings returns events that indicate a conflict or suppression.
func (cp *ControlPlane) Warnings() []Event {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	var out []Event
	for _, ev := range cp.events {
		switch ev.Kind {
		case EventStickyConflict, EventDuplicateMAC, EventFreeze:
			out = append(out, ev)
		}
	}
	return out
}

// MassWithdraws returns the recorded mass-withdraw operations.
func (cp *ControlPlane) MassWithdraws() []MassWithdraw {
	cp.mu.RLock()
	defer cp.mu.RUnlock()
	return append([]MassWithdraw(nil), cp.masses...)
}
