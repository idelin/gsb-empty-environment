package dhcpv6

import (
	"fmt"
	"net/netip"
	"sync"
	"time"
)

type PrefixState uint8

const (
	PrefixFree PrefixState = iota
	PrefixAllocated
	PrefixQuarantined
	PrefixReserved
	PrefixPartiallyAllocated
)

const prefixSplit = PrefixPartiallyAllocated

func (s PrefixState) String() string {
	switch s {
	case PrefixFree:
		return "free"
	case PrefixAllocated:
		return "allocated"
	case PrefixQuarantined:
		return "quarantined"
	case PrefixReserved:
		return "reserved"
	case PrefixPartiallyAllocated:
		return "partially-allocated"
	default:
		return fmt.Sprintf("PrefixState(%d)", uint8(s))
	}
}

type PrefixAllocation struct {
	Prefix    netip.Prefix
	Owner     string
	State     PrefixState
	ExpiresAt time.Time
}

type prefixNode struct {
	prefix    netip.Prefix
	state     PrefixState
	owner     string
	expiresAt time.Time
	parent    *prefixNode
	left      *prefixNode
	right     *prefixNode
}

type PrefixPool struct {
	mu     sync.Mutex
	name   string
	parent netip.Prefix
	root   *prefixNode
}

func NewPrefixPool(name string, parent netip.Prefix) (*PrefixPool, error) {
	if !parent.IsValid() || !parent.Addr().Is6() || parent.Bits() < 0 || parent.Bits() > 128 {
		return nil, fmt.Errorf("%w: %s", ErrInvalidPrefix, parent)
	}
	parent = parent.Masked()
	return &PrefixPool{
		name:   name,
		parent: parent,
		root:   &prefixNode{prefix: parent, state: PrefixFree},
	}, nil
}

func (p *PrefixPool) Name() string {
	if p == nil {
		return ""
	}
	return p.name
}

func (p *PrefixPool) Parent() netip.Prefix {
	if p == nil {
		return netip.Prefix{}
	}
	return p.parent
}

func (p *PrefixPool) Contains(prefix netip.Prefix) bool {
	if p == nil || !prefix.IsValid() {
		return false
	}
	prefix = prefix.Masked()
	return p.parent.Overlaps(prefix) && prefix.Bits() >= p.parent.Bits()
}

func (p *PrefixPool) Allocate(length int, owner string) (netip.Prefix, error) {
	return p.AllocateUntil(length, owner, time.Time{})
}

func (p *PrefixPool) AllocatePrefix(length int, owner string) (netip.Prefix, error) {
	return p.Allocate(length, owner)
}

func (p *PrefixPool) AllocatePrefixUntil(length int, owner string, expiresAt time.Time) (netip.Prefix, error) {
	return p.AllocateUntil(length, owner, expiresAt)
}

func (p *PrefixPool) AllocateUntil(length int, owner string, expiresAt time.Time) (netip.Prefix, error) {
	if p == nil {
		return netip.Prefix{}, ErrInvalidPool
	}
	if length < p.parent.Bits() || length > 128 {
		return netip.Prefix{}, fmt.Errorf("%w: /%d outside /%d pool", ErrInvalidPrefixLength, length, p.parent.Bits())
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	prefix, ok := allocatePrefixNode(p.root, length, owner, expiresAt)
	if !ok {
		return netip.Prefix{}, ErrPoolExhausted
	}
	return prefix, nil
}

func (p *PrefixPool) AllocateExact(prefix netip.Prefix, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return err
	}
	if !p.Contains(prefix) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	if err := occupyPrefixNode(p.root, prefix, PrefixAllocated, owner, expiresAt); err != nil {
		return err
	}
	return nil
}

func (p *PrefixPool) Claim(prefix netip.Prefix, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return err
	}
	if !p.Contains(prefix) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil {
		return occupyPrefixNode(p.root, prefix, PrefixAllocated, owner, expiresAt)
	}
	switch node.state {
	case PrefixAllocated:
		node.owner = owner
		node.expiresAt = expiresAt
		return nil
	case PrefixQuarantined:
		return ErrQuarantined
	case PrefixFree:
		return occupyPrefixNode(p.root, prefix, PrefixAllocated, owner, expiresAt)
	case PrefixReserved:
		return ErrAlreadyAllocated
	default:
		return ErrAlreadyAllocated
	}
}

func (p *PrefixPool) Reserve(prefix netip.Prefix) error {
	if p == nil {
		return ErrInvalidPool
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return err
	}
	if !p.Contains(prefix) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	return occupyPrefixNode(p.root, prefix, PrefixReserved, "", time.Time{})
}

func (p *PrefixPool) Decline(prefix netip.Prefix, until time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return err
	}
	if !p.Contains(prefix) {
		return ErrOutsidePool
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil {
		if err := occupyPrefixNode(p.root, prefix, PrefixQuarantined, "", until); err != nil {
			return err
		}
		return nil
	}
	if node.state == PrefixReserved {
		return ErrAlreadyAllocated
	}
	if node.state != PrefixAllocated && node.state != PrefixQuarantined {
		return ErrNotAllocated
	}
	node.state = PrefixQuarantined
	node.owner = ""
	node.expiresAt = until
	return nil
}

func (p *PrefixPool) Renew(prefix netip.Prefix, owner string, expiresAt time.Time) error {
	if p == nil {
		return ErrInvalidPool
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return err
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil || node.state != PrefixAllocated {
		return ErrNotAllocated
	}
	if owner != "" && node.owner != owner {
		return ErrOwnerMismatch
	}
	node.expiresAt = expiresAt
	return nil
}

func (p *PrefixPool) Release(prefix netip.Prefix) bool {
	if p == nil {
		return false
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return false
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil || (node.state != PrefixAllocated && node.state != PrefixQuarantined && node.state != PrefixReserved) {
		return false
	}
	return releasePrefixNode(node)
}

func (p *PrefixPool) ReleasePrefix(prefix netip.Prefix) bool {
	return p.Release(prefix)
}

func (p *PrefixPool) DeclinePrefix(prefix netip.Prefix, until time.Time) error {
	return p.Decline(prefix, until)
}

func (p *PrefixPool) ReleaseOwner(owner string) int {
	if p == nil || owner == "" {
		return 0
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var nodes []*prefixNode
	collectPrefixNodes(p.root, func(node *prefixNode) {
		if (node.state == PrefixAllocated || node.state == PrefixQuarantined) && node.owner == owner {
			nodes = append(nodes, node)
		}
	})
	for _, node := range nodes {
		releasePrefixNode(node)
	}
	return len(nodes)
}

func (p *PrefixPool) ReclaimExpired(now time.Time) int {
	if p == nil {
		return 0
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var nodes []*prefixNode
	collectPrefixNodes(p.root, func(node *prefixNode) {
		if (node.state == PrefixAllocated || node.state == PrefixQuarantined) &&
			!node.expiresAt.IsZero() && !now.Before(node.expiresAt) {
			nodes = append(nodes, node)
		}
	})
	for _, node := range nodes {
		releasePrefixNode(node)
	}
	return len(nodes)
}

func (p *PrefixPool) Owner(prefix netip.Prefix) (string, bool) {
	if p == nil {
		return "", false
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return "", false
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil || node.state != PrefixAllocated {
		return "", false
	}
	return node.owner, true
}

func (p *PrefixPool) State(prefix netip.Prefix) PrefixState {
	if p == nil {
		return PrefixFree
	}
	prefix, err := normalizePoolPrefix(prefix)
	if err != nil {
		return PrefixFree
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	node := findPrefixNode(p.root, prefix)
	if node == nil {
		return PrefixFree
	}
	return node.state
}

func (p *PrefixPool) FreeBlocks() []netip.Prefix {
	if p == nil {
		return nil
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var blocks []netip.Prefix
	collectFreePrefixes(p.root, &blocks)
	return blocks
}

func (p *PrefixPool) Allocations() []PrefixAllocation {
	if p == nil {
		return nil
	}
	p.mu.Lock()
	defer p.mu.Unlock()
	var allocations []PrefixAllocation
	collectPrefixNodes(p.root, func(node *prefixNode) {
		if node.state == PrefixAllocated || node.state == PrefixQuarantined || node.state == PrefixReserved {
			allocations = append(allocations, PrefixAllocation{
				Prefix:    node.prefix,
				Owner:     node.owner,
				State:     node.state,
				ExpiresAt: node.expiresAt,
			})
		}
	})
	return allocations
}

func allocatePrefixNode(node *prefixNode, length int, owner string, expiresAt time.Time) (netip.Prefix, bool) {
	if node.state == PrefixAllocated || node.state == PrefixQuarantined || node.state == PrefixReserved {
		return netip.Prefix{}, false
	}
	if node.prefix.Bits() == length {
		if node.state != PrefixFree {
			return netip.Prefix{}, false
		}
		node.state = PrefixAllocated
		node.owner = owner
		node.expiresAt = expiresAt
		return node.prefix, true
	}
	if node.state == PrefixFree {
		if !splitPrefixNode(node) {
			return netip.Prefix{}, false
		}
	}
	if prefix, ok := allocatePrefixNode(node.left, length, owner, expiresAt); ok {
		return prefix, true
	}
	return allocatePrefixNode(node.right, length, owner, expiresAt)
}

func occupyPrefixNode(node *prefixNode, target netip.Prefix, state PrefixState, owner string, expiresAt time.Time) error {
	if node.state == PrefixAllocated || node.state == PrefixQuarantined || node.state == PrefixReserved {
		return ErrAlreadyAllocated
	}
	if node.prefix.Bits() == target.Bits() {
		if node.prefix != target {
			return ErrOutsidePool
		}
		if node.state == prefixSplit {
			shrinkPrefixNode(node)
		}
		if node.state != PrefixFree {
			return ErrAlreadyAllocated
		}
		node.state = state
		node.owner = owner
		node.expiresAt = expiresAt
		return nil
	}
	if node.state == PrefixFree {
		if !splitPrefixNode(node) {
			return ErrOutsidePool
		}
	}
	if prefixBitSet(target.Addr(), node.prefix.Bits()) {
		return occupyPrefixNode(node.right, target, state, owner, expiresAt)
	}
	return occupyPrefixNode(node.left, target, state, owner, expiresAt)
}

func splitPrefixNode(node *prefixNode) bool {
	if node == nil || node.state != PrefixFree || node.prefix.Bits() >= 128 {
		return false
	}
	childBits := node.prefix.Bits() + 1
	leftPrefix := netip.PrefixFrom(node.prefix.Addr(), childBits)
	rightAddress := node.prefix.Addr()
	raw := rightAddress.As16()
	byteIndex := node.prefix.Bits() / 8
	bitMask := byte(0x80 >> uint(node.prefix.Bits()%8))
	raw[byteIndex] |= bitMask
	rightAddress = netip.AddrFrom16(raw)
	rightPrefix := netip.PrefixFrom(rightAddress, childBits)
	node.left = &prefixNode{prefix: leftPrefix, state: PrefixFree, parent: node}
	node.right = &prefixNode{prefix: rightPrefix, state: PrefixFree, parent: node}
	node.state = prefixSplit
	node.owner = ""
	node.expiresAt = time.Time{}
	return true
}

func findPrefixNode(node *prefixNode, target netip.Prefix) *prefixNode {
	for node != nil {
		if node.prefix.Bits() == target.Bits() {
			if node.prefix == target {
				return node
			}
			return nil
		}
		if node.prefix.Bits() > target.Bits() || node.state != prefixSplit {
			return nil
		}
		if prefixBitSet(target.Addr(), node.prefix.Bits()) {
			node = node.right
		} else {
			node = node.left
		}
	}
	return nil
}

func releasePrefixNode(node *prefixNode) bool {
	node.state = PrefixFree
	node.owner = ""
	node.expiresAt = time.Time{}
	for node.parent != nil {
		parent := node.parent
		if parent.state != prefixSplit || !shrinkPrefixNode(parent) {
			break
		}
		node = parent
	}
	return true
}

func shrinkPrefixNode(node *prefixNode) bool {
	if node == nil {
		return false
	}
	if node.state == prefixSplit {
		leftFree := shrinkPrefixNode(node.left)
		rightFree := shrinkPrefixNode(node.right)
		if leftFree && rightFree {
			node.left = nil
			node.right = nil
			node.state = PrefixFree
			node.owner = ""
			node.expiresAt = time.Time{}
		}
	}
	return node.state == PrefixFree
}

func collectFreePrefixes(node *prefixNode, out *[]netip.Prefix) {
	if node == nil {
		return
	}
	if node.state == PrefixFree {
		*out = append(*out, node.prefix)
		return
	}
	if node.state == prefixSplit {
		collectFreePrefixes(node.left, out)
		collectFreePrefixes(node.right, out)
	}
}

func collectPrefixNodes(node *prefixNode, visit func(*prefixNode)) {
	if node == nil {
		return
	}
	visit(node)
	if node.state == prefixSplit {
		collectPrefixNodes(node.left, visit)
		collectPrefixNodes(node.right, visit)
	}
}

func prefixBitSet(address netip.Addr, bit int) bool {
	raw := address.As16()
	return raw[bit/8]&(0x80>>uint(bit%8)) != 0
}

func normalizePoolPrefix(prefix netip.Prefix) (netip.Prefix, error) {
	if !prefix.IsValid() || !prefix.Addr().Is6() || prefix.Bits() < 0 || prefix.Bits() > 128 {
		return netip.Prefix{}, fmt.Errorf("%w: %s", ErrInvalidPrefix, prefix)
	}
	if prefix.Addr() != prefix.Masked().Addr() {
		return netip.Prefix{}, fmt.Errorf("%w: %s has host bits set", ErrInvalidPrefix, prefix)
	}
	return prefix, nil
}
