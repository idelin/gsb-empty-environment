package dhcpv6

import (
	"fmt"
	"math/big"
	"net/netip"
	"sync"
	"time"
)

type AddressState uint8

const (
	AddressFree AddressState = iota
	AddressAllocated
	AddressQuarantined
	AddressReserved
)

type AddressAllocation struct {
	Address   netip.Addr
	Owner     string
	State     AddressState
	ExpiresAt time.Time
}

type addressEntry struct {
	owner     string
	state     AddressState
	expiresAt time.Time
}

type AddressPool struct {
	mu       sync.Mutex
	name     string
	prefix   netip.Prefix
	first    netip.Addr
	last     netip.Addr
	cursor   netip.Addr
	capacity *big.Int
	entries  map[netip.Addr]*addressEntry
	reserved map[netip.Addr]struct{}
	excluded []netip.Prefix
}

func NewAddressPool(name string, prefix netip.Prefix) (*AddressPool, error) {
	if !prefix.IsValid() || !prefix.Addr().Is6() || prefix.Addr().Is4In6() || prefix.Bits() < 0 || prefix.Bits() > 128 {
		return nil, fmt.Errorf("%w: %s", ErrInvalidPrefix, prefix)
	}
	prefix = prefix.Masked()
	first := prefix.Addr()
	if prefix.Bits() < 128 {
		first = first.Next()
	}
	last := lastAddress(prefix)
	pool := &AddressPool{
		name:     name,
		prefix:   prefix,
		first:    first,
		last:     last,
		cursor:   first,
		entries:  make(map[netip.Addr]*addressEntry),
		reserved: make(map[netip.Addr]struct{}),
	}
	if prefix.Bits() < 128 {
		pool.capacity = new(big.Int).Lsh(big.NewInt(1), uint(128-prefix.Bits()))
		pool.capacity.Sub(pool.capacity, big.NewInt(1))
	} else {
		pool.capacity = big.NewInt(1)
	}
	return pool, nil
}

func (p *AddressPool) Name() string {
	if p == nil {
		return ""
	}
	return p.name
}

func (p *AddressPool) Prefix() netip.Prefix {
	if p == nil {
		return netip.Prefix{}
	}
	return p.prefix
}

func (p *AddressPool) Contains(address netip.Addr) bool {
	if p == nil || !address.IsValid() || !address.Is6() || address.Is4In6() {
		return false
	}
	return p.prefix.Contains(address)
}

func (p *AddressPool) Exclude(prefix netip.Prefix) error {
	if p == nil {
		return ErrInvalidPool
	}
	if !prefix.IsValid() || !prefix.Addr().Is6() || prefix.Bits() < 0 || prefix.Bits() > 128 {
		return fmt.Errorf("%w: %s", ErrInvalidPrefix, prefix)
	}
	prefix = prefix.Masked()
	if !p.prefix.Overlaps(prefix) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	normalized := make([]netip.Prefix, 0, len(p.excluded)+1)
	covered := false
	for _, existing := range p.excluded {
		if existing.Bits() <= prefix.Bits() && existing.Contains(prefix.Addr()) {
			covered = true
			normalized = append(normalized, existing)
			continue
		}
		if prefix.Bits() <= existing.Bits() && prefix.Contains(existing.Addr()) {
			continue
		}
		normalized = append(normalized, existing)
	}
	if !covered {
		normalized = append(normalized, prefix)
	}
	p.excluded = normalized
	p.capacity = p.capacityLocked()
	return nil
}

func (p *AddressPool) Reserve(address netip.Addr) error {
	if p == nil {
		return ErrInvalidPool
	}
	if !p.Contains(address) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if _, exists := p.entries[address]; exists {
		return ErrAlreadyAllocated
	}
	if _, exists := p.reserved[address]; exists {
		return ErrAlreadyAllocated
	}
	p.reserved[address] = struct{}{}
	p.capacity = p.capacityLocked()
	return nil
}

func (p *AddressPool) Allocate(owner string) (netip.Addr, error) {
	return p.AllocateUntil(owner, time.Time{})
}

func (p *AddressPool) AllocateAddress(owner string) (netip.Addr, error) {
	return p.Allocate(owner)
}

func (p *AddressPool) AllocateAddressUntil(owner string, expiresAt time.Time) (netip.Addr, error) {
	return p.AllocateUntil(owner, expiresAt)
}

func (p *AddressPool) AllocateUntil(owner string, expiresAt time.Time) (netip.Addr, error) {
	if p == nil {
		return netip.Addr{}, ErrInvalidPool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	address, ok := p.findFreeAddressLocked()
	if !ok {
		return netip.Addr{}, ErrPoolExhausted
	}
	p.entries[address] = &addressEntry{owner: owner, state: AddressAllocated, expiresAt: expiresAt}
	p.cursor = nextAddressInclusive(address, p.first, p.last)
	return address, nil
}

func (p *AddressPool) AllocateExact(address netip.Addr, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	if !p.Contains(address) || !p.usableAddress(address) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if err := p.checkAddressFreeLocked(address); err != nil {
		return err
	}
	p.entries[address] = &addressEntry{owner: owner, state: AddressAllocated, expiresAt: expiresAt}
	return nil
}

func (p *AddressPool) Claim(address netip.Addr, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	if !p.Contains(address) || !p.usableAddress(address) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if entry, exists := p.entries[address]; exists {
		switch entry.state {
		case AddressQuarantined:
			return ErrQuarantined
		case AddressAllocated:
			entry.owner = owner
			entry.expiresAt = expiresAt
			return nil
		default:
			return ErrAlreadyAllocated
		}
	}
	if _, exists := p.reserved[address]; exists || p.isExcluded(address) {
		return ErrAlreadyAllocated
	}
	p.entries[address] = &addressEntry{owner: owner, state: AddressAllocated, expiresAt: expiresAt}
	return nil
}

func (p *AddressPool) Renew(address netip.Addr, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	entry, exists := p.entries[address]
	if !exists || entry.state != AddressAllocated {
		return ErrNotAllocated
	}
	if owner != "" && entry.owner != owner {
		return ErrOwnerMismatch
	}
	entry.expiresAt = expiresAt
	return nil
}

func (p *AddressPool) Decline(address netip.Addr, until time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	if !p.Contains(address) || !p.usableAddress(address) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if _, exists := p.reserved[address]; exists {
		return ErrAlreadyAllocated
	}
	p.entries[address] = &addressEntry{state: AddressQuarantined, expiresAt: until}
	return nil
}

func (p *AddressPool) DeclineAddress(address netip.Addr, until time.Time) error {
	return p.Decline(address, until)
}

func (p *AddressPool) Release(address netip.Addr) bool {
	if p == nil {
		return false
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	entry, exists := p.entries[address]
	if !exists || entry.state != AddressAllocated {
		return false
	}
	delete(p.entries, address)
	return true
}

func (p *AddressPool) ReleaseAddress(address netip.Addr) bool {
	return p.Release(address)
}

func (p *AddressPool) ReleaseOwner(owner string) int {
	if p == nil || owner == "" {
		return 0
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var count int
	for address, entry := range p.entries {
		if entry.state == AddressAllocated && entry.owner == owner {
			delete(p.entries, address)
			count++
		}
	}
	return count
}

func (p *AddressPool) ReclaimExpired(now time.Time) int {
	if p == nil {
		return 0
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var count int
	for address, entry := range p.entries {
		if (entry.state == AddressAllocated || entry.state == AddressQuarantined) &&
			!entry.expiresAt.IsZero() && !now.Before(entry.expiresAt) {
			delete(p.entries, address)
			count++
		}
	}
	return count
}

func (p *AddressPool) State(address netip.Addr) AddressState {
	if p == nil {
		return AddressFree
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if _, exists := p.reserved[address]; exists {
		return AddressReserved
	}
	if entry, exists := p.entries[address]; exists {
		return entry.state
	}
	return AddressFree
}

func (p *AddressPool) Owner(address netip.Addr) (string, bool) {
	if p == nil {
		return "", false
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	entry, exists := p.entries[address]
	if !exists || entry.state != AddressAllocated {
		return "", false
	}
	return entry.owner, true
}

func (p *AddressPool) Allocations() []AddressAllocation {
	if p == nil {
		return nil
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	allocations := make([]AddressAllocation, 0, len(p.entries)+len(p.reserved))
	for address, entry := range p.entries {
		allocations = append(allocations, AddressAllocation{
			Address:   address,
			Owner:     entry.owner,
			State:     entry.state,
			ExpiresAt: entry.expiresAt,
		})
	}
	for address := range p.reserved {
		allocations = append(allocations, AddressAllocation{Address: address, State: AddressReserved})
	}
	return allocations
}

func (p *AddressPool) IsFull() bool {
	if p == nil {
		return true
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return p.capacity != nil && big.NewInt(int64(len(p.entries))).Cmp(p.capacity) >= 0
}

func (p *AddressPool) findFreeAddressLocked() (netip.Addr, bool) {
	if p.first.Compare(p.last) > 0 {
		return netip.Addr{}, false
	}
	if p.capacity != nil && big.NewInt(int64(len(p.entries))).Cmp(p.capacity) >= 0 {
		return netip.Addr{}, false
	}
	start := p.cursor
	if !start.IsValid() || start.Compare(p.first) < 0 || start.Compare(p.last) > 0 {
		start = p.first
	}
	current := start
	for {
		if _, exists := p.entries[current]; !exists {
			if _, reserved := p.reserved[current]; !reserved && !p.isExcluded(current) {
				return current, true
			}
		}
		next := nextAddressInclusive(current, p.first, p.last)
		if next == start {
			return netip.Addr{}, false
		}
		current = next
	}
}

func (p *AddressPool) checkAddressFreeLocked(address netip.Addr) error {
	if _, exists := p.reserved[address]; exists || p.isExcluded(address) {
		return ErrAlreadyAllocated
	}
	if entry, exists := p.entries[address]; exists {
		if entry.state == AddressQuarantined {
			return ErrQuarantined
		}
		return ErrAlreadyAllocated
	}
	return nil
}

func (p *AddressPool) isExcluded(address netip.Addr) bool {
	for _, prefix := range p.excluded {
		if prefix.Contains(address) {
			return true
		}
	}
	return false
}

func (p *AddressPool) usableAddress(address netip.Addr) bool {
	if !p.prefix.Contains(address) {
		return false
	}
	if p.prefix.Bits() < 128 && address == p.prefix.Addr() {
		return false
	}
	return true
}

func (p *AddressPool) capacityLocked() *big.Int {
	capacity := new(big.Int)
	if p.prefix.Bits() < 128 {
		capacity.Lsh(big.NewInt(1), uint(128-p.prefix.Bits()))
		capacity.Sub(capacity, big.NewInt(1))
	} else {
		capacity.SetInt64(1)
	}
	for _, excluded := range p.excluded {
		intersection := intersectPrefixes(p.prefix, excluded)
		if !intersection.IsValid() {
			continue
		}
		count := new(big.Int).Lsh(big.NewInt(1), uint(128-intersection.Bits()))
		if p.prefix.Bits() < 128 && intersection.Contains(p.prefix.Addr()) {
			count.Sub(count, big.NewInt(1))
		}
		capacity.Sub(capacity, count)
	}
	for address := range p.reserved {
		if p.usableAddress(address) && !p.isExcluded(address) {
			capacity.Sub(capacity, big.NewInt(1))
		}
	}
	if capacity.Sign() < 0 {
		capacity.SetInt64(0)
	}
	return capacity
}

func intersectPrefixes(left, right netip.Prefix) netip.Prefix {
	switch {
	case left.Bits() <= right.Bits() && left.Contains(right.Addr()):
		return right
	case right.Bits() <= left.Bits() && right.Contains(left.Addr()):
		return left
	default:
		return netip.Prefix{}
	}
}

func nextAddressInclusive(address, first, last netip.Addr) netip.Addr {
	if address.Compare(last) >= 0 {
		return first
	}
	next := address.Next()
	if !next.IsValid() || next.Compare(last) > 0 {
		return first
	}
	return next
}

func lastAddress(prefix netip.Prefix) netip.Addr {
	if prefix.Bits() == 128 {
		return prefix.Addr()
	}
	raw := prefix.Addr().As16()
	for bit := prefix.Bits(); bit < 128; bit++ {
		raw[bit/8] |= 0x80 >> uint(bit%8)
	}
	return netip.AddrFrom16(raw)
}
