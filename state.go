package vrrp

import (
	"bytes"
	"fmt"
	"net"
	"time"
)

// State is the VRRP state-machine state of one virtual router instance.
type State uint8

const (
	// Initialize is the initial and stopped state.
	Initialize State = iota
	// Backup is listening for advertisements and waiting for the Active
	// router to fail or yield.
	Backup
	// Master is the Active (Master) router and owns the virtual addresses.
	Master
)

const (
	// StateInitialize, StateBackup, and StateMaster are descriptive aliases.
	StateInitialize = Initialize
	StateBackup     = Backup
	StateMaster     = Master
	// StateActive is the RFC 9568 term for the Master state.
	StateActive = Master
)

func (s State) String() string {
	switch s {
	case Initialize:
		return "Initialize"
	case Backup:
		return "Backup"
	case Master:
		return "Master"
	default:
		return fmt.Sprintf("State(%d)", uint8(s))
	}
}

// Config describes one virtual router instance.  AdvertisementInterval is the
// local Maximum Advertisement Interval and must be a whole number of
// centiseconds.  PrimaryIP is the router's own primary interface address and
// is used for the RFC 9568 primary-address tie-break; it may be nil when all
// peers have distinct priorities.
//
// PreemptMode controls whether a higher-priority Backup may preempt a
// lower-priority Master.  An address owner (Priority 255) always preempts
// regardless of this setting.
//
// AcceptMode controls whether a non-owner Master accepts data-plane packets
// addressed to the virtual addresses.  It never affects election behavior.
type Config struct {
	VRID                  uint8
	Priority              uint8
	AdvertisementInterval time.Duration
	PreemptMode           bool
	AcceptMode            bool
	VirtualIPs            []net.IP
	PrimaryIP             net.IP
}

// DefaultConfig returns the RFC defaults for the fields that have defaults:
// priority 100, a one-second advertisement interval, and preemption enabled.
func DefaultConfig() Config {
	return Config{
		Priority:              100,
		AdvertisementInterval: time.Second,
		PreemptMode:           true,
	}
}

// Validate checks the configuration for internal consistency.
func (c Config) Validate() error {
	if c.VRID == 0 {
		return fmt.Errorf("%w: VRID must be 1..255", ErrInvalidConfig)
	}
	if c.Priority == 0 {
		return fmt.Errorf("%w: priority 0 is reserved for advertisements that release the virtual router", ErrInvalidConfig)
	}
	if _, err := Centiseconds(c.AdvertisementInterval); err != nil {
		return err
	}
	if len(c.VirtualIPs) == 0 {
		return fmt.Errorf("%w: at least one virtual address is required", ErrInvalidConfig)
	}
	if len(c.VirtualIPs) > 255 {
		return fmt.Errorf("%w: at most 255 virtual addresses are allowed", ErrInvalidConfig)
	}
	family, err := c.AddressFamily()
	if err != nil {
		return err
	}
	if c.PrimaryIP != nil {
		if family == IPv4 && c.PrimaryIP.To4() == nil {
			return fmt.Errorf("%w: primary address is not IPv4", ErrInvalidConfig)
		}
		if family == IPv6 && (c.PrimaryIP.To16() == nil || c.PrimaryIP.To4() != nil) {
			return fmt.Errorf("%w: primary address is not IPv6", ErrInvalidConfig)
		}
	}
	return nil
}

// AddressFamily returns the address family of the virtual addresses.
func (c Config) AddressFamily() (IPVersion, error) {
	if len(c.VirtualIPs) == 0 {
		return 0, fmt.Errorf("%w: no virtual addresses", ErrInvalidConfig)
	}
	family := IPVersion(0)
	for i, ip := range c.VirtualIPs {
		if ip == nil {
			return 0, fmt.Errorf("%w: virtual address %d is nil", ErrInvalidConfig, i)
		}
		switch {
		case ip.To4() != nil:
			if family == IPv6 {
				return 0, fmt.Errorf("%w: mixed IPv4 and IPv6 virtual addresses", ErrInvalidConfig)
			}
			family = IPv4
		case ip.To16() != nil:
			if family == IPv4 {
				return 0, fmt.Errorf("%w: mixed IPv4 and IPv6 virtual addresses", ErrInvalidConfig)
			}
			family = IPv6
		default:
			return 0, fmt.Errorf("%w: virtual address %d has an invalid family", ErrInvalidConfig, i)
		}
	}
	return family, nil
}

// ActionType classifies an event emitted by the state machine.
type ActionType uint8

const (
	// ActionSendAdvertisement requests that the included packet be transmitted
	// immediately.
	ActionSendAdvertisement ActionType = iota + 1
	// ActionTransitionToMaster reports entry into the Master state.
	ActionTransitionToMaster
	// ActionTransitionToBackup reports entry into the Backup state.
	ActionTransitionToBackup
	// ActionTransitionToInitialize reports that the instance has stopped.
	ActionTransitionToInitialize
)

func (t ActionType) String() string {
	switch t {
	case ActionSendAdvertisement:
		return "SendAdvertisement"
	case ActionTransitionToMaster:
		return "TransitionToMaster"
	case ActionTransitionToBackup:
		return "TransitionToBackup"
	case ActionTransitionToInitialize:
		return "TransitionToInitialize"
	default:
		return fmt.Sprintf("ActionType(%d)", uint8(t))
	}
}

// Action is one externally visible state-machine output.  Packet is set for
// ActionSendAdvertisement and is nil for transition actions.
type Action struct {
	Type   ActionType
	From   State
	To     State
	At     time.Time
	Packet *Packet
}

// Advertisement couples a decoded VRRP message with the IP source address of
// the advertisement.  The source address is the sender's primary IPv4 address
// or IPv6 link-local address and is used for the tie-break.
type Advertisement struct {
	Packet   *Packet
	SourceIP net.IP
}

// Instance is one VRRP virtual router (one VRID).  Instances do not share
// timers or election state; different VRIDs may be driven independently.
// Instance methods are not safe for concurrent use.
type Instance struct {
	cfg     Config
	family  IPVersion
	state   State
	started bool

	localAdverInterval uint16

	masterAdverInterval time.Duration
	skewTime            time.Duration
	masterDownInterval  time.Duration
	masterDownTimer     time.Duration
	masterPrimaryIP     net.IP

	adverTimerActive      bool
	masterDownTimerActive bool
	adverDeadline         time.Time
	masterDownDeadline    time.Time
}

// NewInstance validates cfg and creates an Initialize-state instance.
func NewInstance(cfg Config) (*Instance, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	family, err := cfg.AddressFamily()
	if err != nil {
		return nil, err
	}
	cs, err := Centiseconds(cfg.AdvertisementInterval)
	if err != nil {
		return nil, err
	}
	c := cfg
	c.VirtualIPs = cloneIPs(cfg.VirtualIPs)
	if cfg.PrimaryIP != nil {
		c.PrimaryIP = append(net.IP(nil), cfg.PrimaryIP...)
	}
	instance := &Instance{
		cfg:                 c,
		family:              family,
		state:               Initialize,
		localAdverInterval:  cs,
		masterAdverInterval: cfg.AdvertisementInterval,
	}
	instance.recomputeTimers()
	return instance, nil
}

// State returns the current state.
func (v *Instance) State() State {
	return v.state
}

// Started reports whether the instance is running.
func (v *Instance) Started() bool {
	return v.started
}

// VRID returns the configured virtual router identifier.
func (v *Instance) VRID() uint8 {
	return v.cfg.VRID
}

// Priority returns the configured priority.
func (v *Instance) Priority() uint8 {
	return v.cfg.Priority
}

// IPVersion returns the address family of this virtual router.
func (v *Instance) IPVersion() IPVersion {
	return v.family
}

// IsAddressOwner reports whether this instance is configured as the IP
// address owner.  RFC 9568 reserves priority 255 for that role.
func (v *Instance) IsAddressOwner() bool {
	return v.cfg.Priority == PriorityOwner
}

// IsOwner is an alias for IsAddressOwner.
func (v *Instance) IsOwner() bool {
	return v.IsAddressOwner()
}

// PreemptMode reports the configured Preempt_Mode value.
func (v *Instance) PreemptMode() bool {
	return v.cfg.PreemptMode
}

// AcceptMode reports the configured Accept_Mode value.
func (v *Instance) AcceptMode() bool {
	return v.cfg.AcceptMode
}

// AcceptsVirtualAddresses reports whether the local IP stack should accept or
// forward data-plane packets destined for the virtual addresses.  An address
// owner always accepts its own addresses; a non-owner Master accepts them only
// when Accept_Mode is enabled.
func (v *Instance) AcceptsVirtualAddresses() bool {
	return v.state == Master && (v.IsAddressOwner() || v.cfg.AcceptMode)
}

// Config returns a deep copy of the instance configuration.
func (v *Instance) Config() Config {
	c := v.cfg
	c.VirtualIPs = cloneIPs(v.cfg.VirtualIPs)
	if v.cfg.PrimaryIP != nil {
		c.PrimaryIP = append(net.IP(nil), v.cfg.PrimaryIP...)
	}
	return c
}

// VirtualIPs returns a copy of the configured virtual addresses.
func (v *Instance) VirtualIPs() []net.IP {
	return cloneIPs(v.cfg.VirtualIPs)
}

// MasterAdverInterval returns the most recently learned peer advertisement
// interval.  Before a peer advertisement is received it equals the local
// configured interval.
func (v *Instance) MasterAdverInterval() time.Duration {
	return v.masterAdverInterval
}

// MasterPrimaryIP returns the last advertised primary IP address of the peer
// acting as Master.  It is nil before a peer advertisement has been received.
func (v *Instance) MasterPrimaryIP() net.IP {
	return cloneIP(v.masterPrimaryIP)
}

// SkewTime returns the current Skew_Time, computed in centiseconds from the
// local priority and the learned Master_Adver_Interval.
func (v *Instance) SkewTime() time.Duration {
	return v.skewTime
}

// MasterDownInterval returns the current Master_Down_Interval computed from
// the learned Master_Adver_Interval.
func (v *Instance) MasterDownInterval() time.Duration {
	return v.masterDownInterval
}

// MasterDownTimer returns the duration to which the Master_Down_Timer was last
// set.  It differs from MasterDownInterval after a priority-zero advertisement,
// where it is set to Skew_Time.
func (v *Instance) MasterDownTimer() time.Duration {
	return v.masterDownTimer
}

// MasterDownDeadline returns the Master_Down_Timer deadline when armed.
func (v *Instance) MasterDownDeadline() (time.Time, bool) {
	if !v.masterDownTimerActive {
		return time.Time{}, false
	}
	return v.masterDownDeadline, true
}

// AdvertisementDeadline returns the advertisement timer deadline when armed.
func (v *Instance) AdvertisementDeadline() (time.Time, bool) {
	if !v.adverTimerActive {
		return time.Time{}, false
	}
	return v.adverDeadline, true
}

// NextDeadline returns the earliest armed timer deadline.
func (v *Instance) NextDeadline() (time.Time, bool) {
	switch {
	case v.adverTimerActive && v.masterDownTimerActive:
		if v.adverDeadline.Before(v.masterDownDeadline) {
			return v.adverDeadline, true
		}
		return v.masterDownDeadline, true
	case v.adverTimerActive:
		return v.adverDeadline, true
	case v.masterDownTimerActive:
		return v.masterDownDeadline, true
	default:
		return time.Time{}, false
	}
}

// Start transitions the instance out of Initialize.  An address owner
// (Priority 255) becomes Master immediately; every other router becomes
// Backup and arms its Master_Down_Timer.
func (v *Instance) Start(now time.Time) ([]Action, error) {
	if v.started {
		return nil, ErrAlreadyStarted
	}
	v.started = true
	from := v.state
	if v.IsAddressOwner() {
		return v.becomeMaster(now, from), nil
	}

	v.state = Backup
	v.masterPrimaryIP = nil
	v.masterAdverInterval = v.cfg.AdvertisementInterval
	v.recomputeTimers()
	v.masterDownTimer = v.masterDownInterval
	v.masterDownTimerActive = true
	v.masterDownDeadline = now.Add(v.masterDownInterval)
	v.adverTimerActive = false
	return []Action{{
		Type: ActionTransitionToBackup,
		From: from,
		To:   Backup,
		At:   now,
	}}, nil
}

// HandlePacket processes a decoded advertisement for this instance.  source is
// the IPv4 source address or IPv6 link-local source address of the packet.
func (v *Instance) HandlePacket(p *Packet, source net.IP, now time.Time) ([]Action, error) {
	if !v.started {
		return nil, ErrNotStarted
	}
	if p == nil {
		return nil, fmt.Errorf("%w: nil packet", ErrInvalidPacket)
	}
	if p.VRID != v.cfg.VRID {
		return nil, fmt.Errorf("%w: packet VRID %d, instance VRID %d", ErrVRIDMismatch, p.VRID, v.cfg.VRID)
	}
	if err := v.validateReceivedPacket(p, source); err != nil {
		return nil, err
	}

	peerIP := cloneIP(source)
	switch v.state {
	case Backup:
		return v.backupReceive(p, peerIP, now), nil
	case Master:
		return v.masterReceive(p, peerIP, now), nil
	case Initialize:
		return nil, ErrNotStarted
	default:
		return nil, fmt.Errorf("vrrp: invalid state %d", v.state)
	}
}

// HandleAdvertisement processes an Advertisement.
func (v *Instance) HandleAdvertisement(ad Advertisement, now time.Time) ([]Action, error) {
	return v.HandlePacket(ad.Packet, ad.SourceIP, now)
}

// Receive is an alias for HandlePacket.
func (v *Instance) Receive(p *Packet, source net.IP, now time.Time) ([]Action, error) {
	return v.HandlePacket(p, source, now)
}

// HandleRawAdvertisement decodes and processes an advertisement.  For IPv6,
// src and dst are the IPv6 source and destination needed for checksum
// verification; for IPv4 they are ignored.
func (v *Instance) HandleRawAdvertisement(data []byte, ipVersion IPVersion, src, dst net.IP, now time.Time) ([]Action, error) {
	if ipVersion != v.family {
		return nil, fmt.Errorf("%w: packet family %s, instance family %s", ErrInvalidPacket, ipVersion, v.family)
	}
	p, err := Parse(data, ipVersion, src, dst)
	if err != nil {
		return nil, err
	}
	return v.HandlePacket(p, src, now)
}

// Tick advances the clock and fires any expired timer.  Callers may invoke it
// at any granularity; a timer expires on the first Tick at or after its
// deadline.
func (v *Instance) Tick(now time.Time) []Action {
	if !v.started {
		return nil
	}
	switch v.state {
	case Master:
		if v.adverTimerActive && !now.Before(v.adverDeadline) {
			v.adverDeadline = now.Add(v.cfg.AdvertisementInterval)
			return []Action{v.sendAction(v.cfg.Priority, now)}
		}
	case Backup:
		if v.masterDownTimerActive && !now.Before(v.masterDownDeadline) {
			return v.becomeMaster(now, Backup)
		}
	}
	return nil
}

// Shutdown implements the graceful retirement path.  A Master sends one
// priority-zero advertisement, which causes Backups to arm their Skew_Time
// takeover timers rather than wait for the full Master_Down_Interval.
func (v *Instance) Shutdown(now time.Time) []Action {
	if !v.started {
		return nil
	}
	from := v.state
	var actions []Action
	if v.state == Master {
		actions = append(actions, v.sendAction(PriorityRelease, now))
	}
	v.started = false
	v.state = Initialize
	v.adverTimerActive = false
	v.masterDownTimerActive = false
	v.adverDeadline = time.Time{}
	v.masterDownDeadline = time.Time{}
	actions = append(actions, Action{
		Type: ActionTransitionToInitialize,
		From: from,
		To:   Initialize,
		At:   now,
	})
	return actions
}

func (v *Instance) backupReceive(p *Packet, peerIP net.IP, now time.Time) []Action {
	if p.Priority == PriorityRelease {
		v.masterAdverInterval = p.AdverInterval()
		v.masterPrimaryIP = peerIP
		v.recomputeTimers()
		v.masterDownTimer = v.skewTime
		v.masterDownTimerActive = true
		v.masterDownDeadline = now.Add(v.skewTime)
		return nil
	}

	canPreempt := v.cfg.PreemptMode || v.IsAddressOwner()
	if !canPreempt || p.Priority >= v.cfg.Priority {
		v.masterAdverInterval = p.AdverInterval()
		v.masterPrimaryIP = peerIP
		v.recomputeTimers()
		v.masterDownTimer = v.masterDownInterval
		v.masterDownTimerActive = true
		v.masterDownDeadline = now.Add(v.masterDownInterval)
		return nil
	}

	return v.becomeMaster(now, Backup)
}

func (v *Instance) masterReceive(p *Packet, peerIP net.IP, now time.Time) []Action {
	if p.Priority == PriorityRelease {
		return nil
	}
	if !peerOutranks(p.Priority, peerIP, v.cfg.Priority, v.cfg.PrimaryIP) {
		return nil
	}

	v.adverTimerActive = false
	v.adverDeadline = time.Time{}
	v.masterAdverInterval = p.AdverInterval()
	v.masterPrimaryIP = peerIP
	v.recomputeTimers()
	v.masterDownTimer = v.masterDownInterval
	v.masterDownTimerActive = true
	v.masterDownDeadline = now.Add(v.masterDownInterval)
	v.state = Backup
	return []Action{{
		Type: ActionTransitionToBackup,
		From: Master,
		To:   Backup,
		At:   now,
	}}
}

func (v *Instance) becomeMaster(now time.Time, from State) []Action {
	v.state = Master
	v.masterPrimaryIP = nil
	v.masterDownTimerActive = false
	v.masterDownDeadline = time.Time{}
	v.adverTimerActive = true
	v.adverDeadline = now.Add(v.cfg.AdvertisementInterval)
	v.masterAdverInterval = v.cfg.AdvertisementInterval
	v.recomputeTimers()

	actions := make([]Action, 0, 2)
	if from != Master {
		actions = append(actions, Action{
			Type: ActionTransitionToMaster,
			From: from,
			To:   Master,
			At:   now,
		})
	}
	actions = append(actions, v.sendAction(v.cfg.Priority, now))
	return actions
}

func (v *Instance) sendAction(priority uint8, now time.Time) Action {
	return Action{
		Type: ActionSendAdvertisement,
		From: v.state,
		To:   v.state,
		At:   now,
		Packet: &Packet{
			Version:     Version,
			Type:        TypeAdvertisement,
			VRID:        v.cfg.VRID,
			Priority:    priority,
			MaxAdverInt: v.localAdverInterval,
			VirtualIPs:  cloneIPs(v.cfg.VirtualIPs),
		},
	}
}

func (v *Instance) recomputeTimers() {
	rawCS := int64(v.masterAdverInterval / Centisecond)
	if rawCS < 0 {
		rawCS = 0
	}
	if rawCS > int64(MaxAdverInterval) {
		rawCS = int64(MaxAdverInterval)
	}
	intervalCS := uint16(rawCS)
	v.skewTime = DurationFromCentiseconds(SkewTimeCentiseconds(v.cfg.Priority, intervalCS))
	v.masterDownInterval = DurationFromCentiseconds(MasterDownIntervalCentiseconds(v.cfg.Priority, intervalCS))
}

func (v *Instance) validateReceivedPacket(p *Packet, source net.IP) error {
	version, typ := p.Version, p.Type
	if version == 0 {
		version = Version
	}
	if typ == 0 {
		typ = TypeAdvertisement
	}
	if version != Version || typ != TypeAdvertisement {
		return fmt.Errorf("%w: version=%d type=%d", ErrInvalidPacket, version, typ)
	}
	if p.MaxAdverInt == 0 || p.MaxAdverInt > MaxAdverInterval {
		return fmt.Errorf("%w: advertisement interval %d is outside 1..4095", ErrInvalidPacket, p.MaxAdverInt)
	}
	if err := p.validateAddresses(v.family); err != nil {
		return err
	}
	if source != nil {
		if v.family == IPv4 && source.To4() == nil {
			return fmt.Errorf("%w: IPv4 source address required", ErrInvalidPacket)
		}
		if v.family == IPv6 && (source.To16() == nil || source.To4() != nil) {
			return fmt.Errorf("%w: IPv6 source address required", ErrInvalidPacket)
		}
	}
	return nil
}

// SkewTimeCentiseconds computes RFC 9568 Skew_Time in centiseconds:
//
//	((256 - Priority) * Master_Adver_Interval) / 256
func SkewTimeCentiseconds(priority uint8, masterAdverInterval uint16) uint16 {
	return uint16(((256 - uint32(priority)) * uint32(masterAdverInterval)) / 256)
}

// MasterDownIntervalCentiseconds computes RFC 9568 Master_Down_Interval in
// centiseconds:
//
//	(3 * Master_Adver_Interval) + Skew_Time
func MasterDownIntervalCentiseconds(priority uint8, masterAdverInterval uint16) uint16 {
	return 3*masterAdverInterval + SkewTimeCentiseconds(priority, masterAdverInterval)
}

// SkewTime computes Skew_Time from a whole-centisecond Master_Adver_Interval.
// Fractional centiseconds are truncated.
func SkewTime(priority uint8, masterAdverInterval time.Duration) time.Duration {
	rawCS := int64(masterAdverInterval / Centisecond)
	if rawCS < 0 {
		rawCS = 0
	}
	if rawCS > int64(MaxAdverInterval) {
		rawCS = int64(MaxAdverInterval)
	}
	cs := uint16(rawCS)
	return DurationFromCentiseconds(SkewTimeCentiseconds(priority, cs))
}

// MasterDownInterval computes Master_Down_Interval from a whole-centisecond
// Master_Adver_Interval.  Fractional centiseconds are truncated.
func MasterDownInterval(priority uint8, masterAdverInterval time.Duration) time.Duration {
	rawCS := int64(masterAdverInterval / Centisecond)
	if rawCS < 0 {
		rawCS = 0
	}
	if rawCS > int64(MaxAdverInterval) {
		rawCS = int64(MaxAdverInterval)
	}
	cs := uint16(rawCS)
	return DurationFromCentiseconds(MasterDownIntervalCentiseconds(priority, cs))
}

func peerOutranks(peerPriority uint8, peerIP net.IP, localPriority uint8, localIP net.IP) bool {
	if peerPriority > localPriority {
		return true
	}
	if peerPriority < localPriority {
		return false
	}
	return compareIP(peerIP, localIP) > 0
}

func compareIP(a, b net.IP) int {
	if a == nil {
		if b == nil {
			return 0
		}
		return -1
	}
	if b == nil {
		return 1
	}
	an, bn := a.To16(), b.To16()
	if an == nil || bn == nil {
		return bytes.Compare(a, b)
	}
	return bytes.Compare(an, bn)
}
