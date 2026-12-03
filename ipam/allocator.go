package ipam

import (
	"errors"
	"net"
	"sync"
	"time"
)

// AllocateOptions describes one CNI ADD request. ContainerID plus IfName
// uniquely identify a lease; Options without an IP request a dynamic cold
// address.
type AllocateOptions struct {
	// ContainerID is the CNI runtime container identifier.
	ContainerID string
	// IfName is the network interface name inside the container.
	IfName string
	// RequestedIP optionally pins a static address. nil requests dynamic
	// allocation.
	RequestedIP net.IP
	// Family selects IPv4/IPv6 for dynamic requests. FamilyUnspecified
	// prefers IPv4 when configured, otherwise IPv6.
	Family IPFamily
	// TTL is the lease lifetime. Zero or negative values create a
	// non-expiring lease.
	TTL time.Duration
}

// Lease is the caller-visible record for one (ContainerID, IfName). A
// single lease may carry one address per family for dual-stack replay.
type Lease struct {
	ContainerID string
	IfName      string
	IPs         []net.IP
	// ExpiresAt is zero for permanent leases.
	ExpiresAt time.Time
}

// FirstIP returns the most recently allocated address, if any.
func (l Lease) FirstIP() net.IP {
	if len(l.IPs) == 0 {
		return nil
	}
	return l.IPs[0]
}

// IPv4 returns the leased IPv4 address or nil.
func (l Lease) IPv4() net.IP {
	for _, ip := range l.IPs {
		if ParseFamily(ip) == FamilyIPv4 {
			return ip
		}
	}
	return nil
}

// IPv6 returns the leased IPv6 address or nil.
func (l Lease) IPv6() net.IP {
	for _, ip := range l.IPs {
		if ParseFamily(ip) == FamilyIPv6 {
			return ip
		}
	}
	return nil
}

type leaseKey struct {
	containerID string
	ifName      string
}

type leaseAllocation struct {
	rangeIndex int
	absolute   Uint128
	family     IPFamily
}

// leaseRecord holds the internal per-family offset bookkeeping needed for
// atomic release and idempotent replay.
type leaseRecord struct {
	containerID string
	ifName      string
	ips         []net.IP
	families    map[IPFamily]bool
	allocs      []leaseAllocation
	expiresAt   time.Time
}

func (rec *leaseRecord) snapshot() Lease {
	ips := make([]net.IP, 0, len(rec.ips))
	for _, ip := range rec.ips {
		ips = append(ips, append(net.IP(nil), ip...))
	}
	return Lease{
		ContainerID: rec.containerID,
		IfName:      rec.ifName,
		IPs:         ips,
		ExpiresAt:   rec.expiresAt,
	}
}

// Allocator is a goroutine-safe in-memory dual-stack CIDR bitmap IPAM.
type Allocator struct {
	mu     sync.Mutex
	ranges []*addrRange
	leases map[leaseKey]*leaseRecord
	now    func() time.Time
}

// Option customizes an Allocator.
type Option func(*Allocator)

// WithClock overrides the wall clock, primarily for deterministic expiry
// tests.
func WithClock(now func() time.Time) Option {
	return func(a *Allocator) {
		if now != nil {
			a.now = now
		}
	}
}

// New validates the full configuration and constructs an Allocator.
func New(cfg Config, opts ...Option) (*Allocator, error) {
	if len(cfg.Ranges) == 0 {
		return nil, configError(-1, "at least one Range is required")
	}
	a := &Allocator{
		leases: make(map[leaseKey]*leaseRecord),
		now:    time.Now,
	}
	for idx, rcfg := range cfg.Ranges {
		r, err := buildRange(rcfg, idx)
		if err != nil {
			return nil, err
		}
		a.ranges = append(a.ranges, r)
	}
	if err := validateRangesOverlap(a.ranges); err != nil {
		return nil, err
	}
	for _, opt := range opts {
		opt(a)
	}
	return a, nil
}

// Allocate handles a CNI ADD. Repeating the same (ContainerID, IfName)
// returns the existing lease instead of consuming another address.
func (a *Allocator) Allocate(opts AllocateOptions) (Lease, error) {
	if opts.ContainerID == "" || opts.IfName == "" {
		return Lease{}, errors.New("ipam: ContainerID and IfName are required")
	}
	a.mu.Lock()
	defer a.mu.Unlock()

	key := leaseKey{containerID: opts.ContainerID, ifName: opts.IfName}
	if rec, ok := a.leases[key]; ok {
		if rec.expiresAt.IsZero() || !a.now().After(rec.expiresAt) {
			return a.replayLocked(rec, opts)
		}
		// Expired lease: reclaim every held address before reusing the key.
		a.removeLeaseLocked(rec)
		delete(a.leases, key)
	}

	rec := &leaseRecord{
		containerID: opts.ContainerID,
		ifName:      opts.IfName,
		families:    make(map[IPFamily]bool),
	}
	a.leases[key] = rec

	if opts.RequestedIP != nil {
		lease, err := a.allocateStaticLocked(rec, opts)
		if err != nil {
			delete(a.leases, key)
			return Lease{}, err
		}
		return lease, nil
	}
	lease, err := a.allocateDynamicLocked(rec, opts)
	if err != nil {
		delete(a.leases, key)
		return Lease{}, err
	}
	return lease, nil
}

// replayLocked enforces idempotent ADD semantics.
func (a *Allocator) replayLocked(rec *leaseRecord, opts AllocateOptions) (Lease, error) {
	if opts.RequestedIP != nil {
		family := ParseFamily(opts.RequestedIP)
		if family == FamilyUnspecified {
			return Lease{}, errors.New("ipam: invalid requested IP")
		}
		if rec.families[family] {
			for _, ip := range rec.ips {
				if ParseFamily(ip) == family && sameIP(ip, opts.RequestedIP) {
					return rec.snapshot(), nil
				}
			}
			return Lease{}, ErrLeaseConflict
		}
		// Extend an existing single-family lease to dual stack.
		rec.expiresAt = expiryFrom(a.now(), opts.TTL)
		return a.allocateStaticLocked(rec, opts)
	}

	family := opts.Family
	if family == FamilyUnspecified {
		// A replay without a family returns the existing lease; it never
		// guesses and silently grows a single-family lease.
		return rec.snapshot(), nil
	}
	if rec.families[family] {
		return rec.snapshot(), nil
	}
	dynOpts := opts
	dynOpts.Family = family
	rec.expiresAt = expiryFrom(a.now(), opts.TTL)
	return a.allocateDynamicLocked(rec, dynOpts)
}

func expiryFrom(now time.Time, ttl time.Duration) time.Time {
	if ttl <= 0 {
		return time.Time{}
	}
	return now.Add(ttl)
}
