package vrrp

import (
	"fmt"
	"net"
	"sort"
	"time"
)

// Cluster owns a set of virtual router instances indexed by VRID.  Packets are
// dispatched by VRID, so instances for different virtual routers never share
// election state or timers.
type Cluster struct {
	instances map[uint8]*Instance
}

// NewCluster creates an empty cluster.
func NewCluster() *Cluster {
	return &Cluster{instances: make(map[uint8]*Instance)}
}

// Add registers an existing instance.  Registering a duplicate VRID fails.
func (c *Cluster) Add(instance *Instance) error {
	if instance == nil {
		return fmt.Errorf("%w: nil instance", ErrInvalidConfig)
	}
	vrid := instance.VRID()
	if _, exists := c.instances[vrid]; exists {
		return fmt.Errorf("%w: VRID %d already registered", ErrInvalidConfig, vrid)
	}
	c.instances[vrid] = instance
	return nil
}

// AddConfig creates and registers an instance.
func (c *Cluster) AddConfig(cfg Config) (*Instance, error) {
	instance, err := NewInstance(cfg)
	if err != nil {
		return nil, err
	}
	if err := c.Add(instance); err != nil {
		return nil, err
	}
	return instance, nil
}

// Instance returns the instance registered for vrid.
func (c *Cluster) Instance(vrid uint8) (*Instance, bool) {
	instance, ok := c.instances[vrid]
	return instance, ok
}

// Instances returns all registered instances in ascending VRID order.
func (c *Cluster) Instances() []*Instance {
	vrIDs := make([]int, 0, len(c.instances))
	for vrid := range c.instances {
		vrIDs = append(vrIDs, int(vrid))
	}
	sort.Ints(vrIDs)
	out := make([]*Instance, 0, len(vrIDs))
	for _, vrid := range vrIDs {
		out = append(out, c.instances[uint8(vrid)])
	}
	return out
}

// Start starts every instance.  The returned map is keyed by VRID; an error
// stops processing at the first failing instance.
func (c *Cluster) Start(now time.Time) (map[uint8][]Action, error) {
	actions := make(map[uint8][]Action)
	for _, instance := range c.Instances() {
		a, err := instance.Start(now)
		if err != nil {
			return actions, err
		}
		if len(a) > 0 {
			actions[instance.VRID()] = a
		}
	}
	return actions, nil
}

// Tick advances every instance and returns actions keyed by VRID.
func (c *Cluster) Tick(now time.Time) map[uint8][]Action {
	actions := make(map[uint8][]Action)
	for _, instance := range c.Instances() {
		if a := instance.Tick(now); len(a) > 0 {
			actions[instance.VRID()] = a
		}
	}
	return actions
}

// HandlePacket dispatches a packet to the instance matching its VRID.  It
// returns actions keyed by VRID.
func (c *Cluster) HandlePacket(p *Packet, source net.IP, now time.Time) (map[uint8][]Action, error) {
	if p == nil {
		return nil, fmt.Errorf("%w: nil packet", ErrInvalidPacket)
	}
	instance, ok := c.instances[p.VRID]
	if !ok {
		return nil, fmt.Errorf("%w: VRID %d is not configured", ErrVRIDMismatch, p.VRID)
	}
	a, err := instance.HandlePacket(p, source, now)
	if err != nil {
		return nil, err
	}
	actions := make(map[uint8][]Action)
	if len(a) > 0 {
		actions[p.VRID] = a
	}
	return actions, nil
}

// HandleRawAdvertisement dispatches a raw advertisement to the instance
// matching its VRID.
func (c *Cluster) HandleRawAdvertisement(data []byte, ipVersion IPVersion, src, dst net.IP, now time.Time) (map[uint8][]Action, error) {
	if len(data) < 2 {
		return nil, fmt.Errorf("%w: message shorter than 2 bytes", ErrInvalidPacket)
	}
	instance, ok := c.instances[data[1]]
	if !ok {
		return nil, fmt.Errorf("%w: VRID %d is not configured", ErrVRIDMismatch, data[1])
	}
	if ipVersion != instance.IPVersion() {
		return nil, fmt.Errorf("%w: packet family %s, instance family %s", ErrInvalidPacket, ipVersion, instance.IPVersion())
	}
	p, err := Parse(data, ipVersion, src, dst)
	if err != nil {
		return nil, err
	}
	return c.HandlePacket(p, src, now)
}

// Shutdown gracefully stops every instance and returns actions keyed by VRID.
func (c *Cluster) Shutdown(now time.Time) map[uint8][]Action {
	actions := make(map[uint8][]Action)
	for _, instance := range c.Instances() {
		if a := instance.Shutdown(now); len(a) > 0 {
			actions[instance.VRID()] = a
		}
	}
	return actions
}
