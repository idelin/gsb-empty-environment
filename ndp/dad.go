package ndp

import (
	"fmt"
	"net"
	"sync"
	"time"
)

// DADState is the result of duplicate address detection.
type DADState uint8

const (
	DAD_PROBING DADState = iota
	DAD_UNIQUE
	DAD_DUPLICATE
)

const (
	DADProbing   = DAD_PROBING
	DADUnique    = DAD_UNIQUE
	DADDuplicate = DAD_DUPLICATE
)

func (s DADState) String() string {
	switch s {
	case DAD_PROBING:
		return "DAD_PROBING"
	case DAD_UNIQUE:
		return "DAD_UNIQUE"
	case DAD_DUPLICATE:
		return "DAD_DUPLICATE"
	default:
		return fmt.Sprintf("DADState(%d)", uint8(s))
	}
}

// DADConfig controls a DuplicateAddressDetector. A zero Config uses the RFC
// 4861 defaults.
type DADConfig struct {
	Clock               Clock
	RetransTimer        time.Duration
	MaxMulticastSolicit int

	SendSolicitation func(NeighborSolicitation)
	OnDuplicate      func(target net.IP)
}

// DuplicateAddressDetector performs RFC 4862 DAD using RFC 4861 Neighbor
// Solicitations from the unspecified address to the tentative address's
// Solicited-Node multicast group.
type DuplicateAddressDetector struct {
	mu sync.Mutex

	cfg       DADConfig
	target    net.IP
	linkAddr  net.HardwareAddr
	state     DADState
	attempts  int
	nextEvent time.Time
	started   bool
}

// DAD is a short alias for DuplicateAddressDetector.
type DAD = DuplicateAddressDetector

// NewDuplicateAddressDetector creates a detector for tentative. linkAddr is
// the link-layer address of the interface performing DAD and is used to
// discard a reflected copy of the node's own advertisement, if one arrives.
func NewDuplicateAddressDetector(tentative net.IP, linkAddr net.HardwareAddr, configs ...DADConfig) (*DuplicateAddressDetector, error) {
	ip, err := ipv6Bytes(tentative)
	if err != nil {
		return nil, err
	}
	var cfg DADConfig
	if len(configs) > 0 {
		cfg = configs[0]
	}
	cfg = normalizeDADConfig(cfg)
	return &DuplicateAddressDetector{
		cfg:      cfg,
		target:   ip,
		linkAddr: cloneMAC(linkAddr),
		state:    DAD_PROBING,
	}, nil
}

// NewDAD is an alias for NewDuplicateAddressDetector.
func NewDAD(tentative net.IP, linkAddr net.HardwareAddr, configs ...DADConfig) (*DuplicateAddressDetector, error) {
	return NewDuplicateAddressDetector(tentative, linkAddr, configs...)
}

func normalizeDADConfig(cfg DADConfig) DADConfig {
	if cfg.RetransTimer <= 0 {
		cfg.RetransTimer = DefaultRetransTimer
	}
	if cfg.MaxMulticastSolicit <= 0 {
		cfg.MaxMulticastSolicit = DefaultMaxMulticastSolicit
	}
	if cfg.Clock == nil {
		cfg.Clock = realClock{}
	}
	return cfg
}

// Start sends the first DAD NS. Calling Start again is a no-op.
func (d *DuplicateAddressDetector) Start() error {
	d.mu.Lock()
	if d.started {
		d.mu.Unlock()
		return nil
	}
	d.started = true
	d.attempts = 1
	now := d.cfg.Clock.Now()
	d.nextEvent = now.Add(d.cfg.RetransTimer)
	action := d.solicitationLocked()
	d.mu.Unlock()
	d.apply([]cacheAction{action})
	return nil
}

// Tick advances DAD retransmission and completion timers.
func (d *DuplicateAddressDetector) Tick() {
	now := d.cfg.Clock.Now()
	var actions []cacheAction

	d.mu.Lock()
	if d.started && d.state == DAD_PROBING {
		for !now.Before(d.nextEvent) {
			if d.attempts >= d.cfg.MaxMulticastSolicit {
				d.state = DAD_UNIQUE
				d.nextEvent = time.Time{}
				break
			}
			d.attempts++
			d.nextEvent = d.nextEvent.Add(d.cfg.RetransTimer)
			actions = append(actions, d.solicitationLocked())
		}
	}
	d.mu.Unlock()

	d.apply(actions)
}

// TickAt advances DAD timers to now.
func (d *DuplicateAddressDetector) TickAt(now time.Time) {
	d.mu.Lock()
	var actions []cacheAction
	if d.started && d.state == DAD_PROBING {
		for !now.Before(d.nextEvent) {
			if d.attempts >= d.cfg.MaxMulticastSolicit {
				d.state = DAD_UNIQUE
				d.nextEvent = time.Time{}
				break
			}
			d.attempts++
			d.nextEvent = d.nextEvent.Add(d.cfg.RetransTimer)
			actions = append(actions, d.solicitationLocked())
		}
	}
	d.mu.Unlock()
	d.apply(actions)
}

func (d *DuplicateAddressDetector) solicitationLocked() cacheAction {
	return cacheAction{
		kind: actionSendSolicitation,
		solicit: NeighborSolicitation{
			Target:      cloneIP(d.target),
			Source:      net.IPv6unspecified,
			Destination: SolicitedNodeMulticast(d.target),
			Attempt:     d.attempts,
			Unicast:     false,
		},
	}
}

func (d *DuplicateAddressDetector) apply(actions []cacheAction) {
	if d.cfg.SendSolicitation == nil {
		return
	}
	for _, action := range actions {
		d.cfg.SendSolicitation(action.solicit)
	}
}

// Status returns the current DAD result. PROBING means DAD is still running.
func (d *DuplicateAddressDetector) Status() DADState {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.state
}

// ProbesSent returns the number of DAD solicitations sent so far.
func (d *DuplicateAddressDetector) ProbesSent() int {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.attempts
}

// ObserveNA processes a received Neighbor Advertisement. It reports true and
// moves to DAD_DUPLICATE when the advertisement claims the tentative target.
// An advertisement carrying our own link-layer address is treated as a
// reflected copy and does not end DAD.
func (d *DuplicateAddressDetector) ObserveNA(na NeighborAdvertisement) bool {
	target, err := ipv6Bytes(na.Target)
	if err != nil || !equalIP(target, d.target) {
		return false
	}
	if len(d.linkAddr) > 0 && na.TargetLinkLayerAddress != nil && equalMAC(d.linkAddr, na.TargetLinkLayerAddress) {
		return false
	}

	d.mu.Lock()
	if d.state != DAD_PROBING {
		d.mu.Unlock()
		return false
	}
	d.state = DAD_DUPLICATE
	d.nextEvent = time.Time{}
	callback := d.cfg.OnDuplicate
	d.mu.Unlock()

	if callback != nil {
		callback(cloneIP(d.target))
	}
	return true
}

// ObserveNS processes a received Neighbor Solicitation. Another node probing
// the same tentative target is a duplicate-address conflict.
func (d *DuplicateAddressDetector) ObserveNS(ns NeighborSolicitation) bool {
	target, err := ipv6Bytes(ns.Target)
	if err != nil || !equalIP(target, d.target) {
		return false
	}
	if ns.Source != nil && ns.Source.IsUnspecified() {
		// A DAD NS from :: can only identify the target, which is us.
		// Treat it as a conflict when it comes from an external caller.
		return d.markDuplicate()
	}
	if ns.Source != nil && equalIP(ns.Source, d.target) {
		return false
	}
	return d.markDuplicate()
}

func (d *DuplicateAddressDetector) markDuplicate() bool {
	d.mu.Lock()
	if d.state != DAD_PROBING {
		d.mu.Unlock()
		return false
	}
	d.state = DAD_DUPLICATE
	d.nextEvent = time.Time{}
	callback := d.cfg.OnDuplicate
	d.mu.Unlock()

	if callback != nil {
		callback(cloneIP(d.target))
	}
	return true
}

func equalIP(a, b net.IP) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
