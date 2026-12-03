package ipam

import (
	"errors"
	"sort"
)

func (a *Allocator) allocateStaticLocked(rec *leaseRecord, opts AllocateOptions) (Lease, error) {
	ip := canonicalIP(opts.RequestedIP)
	family := ParseFamily(ip)
	if family == FamilyUnspecified {
		return Lease{}, errors.New("ipam: invalid requested IP")
	}
	if rec.families[family] {
		for _, existing := range rec.ips {
			if ParseFamily(existing) == family {
				if sameIP(existing, ip) {
					return rec.snapshot(), nil
				}
				return Lease{}, ErrLeaseConflict
			}
		}
	}

	for _, r := range a.ranges {
		if r.sub.family != family {
			continue
		}
		offset, err := r.sub.offsetOf(ip)
		if err != nil {
			if errors.Is(err, ErrOutOfRange) {
				continue
			}
			return Lease{}, err
		}
		if !r.containsOffset(offset) {
			continue
		}
		// Test-and-set under the allocator mutex makes two containers
		// racing on one static IP fail atomically with ErrIPInUse.
		if err := r.allocateStatic(offset); err != nil {
			return Lease{}, err
		}
		rec.ips = append(rec.ips, ip)
		rec.families[family] = true
		rec.allocs = append(rec.allocs, leaseAllocation{
			rangeIndex: r.index,
			absolute:   offset,
			family:     family,
		})
		rec.expiresAt = expiryFrom(a.now(), opts.TTL)
		return rec.snapshot(), nil
	}
	return Lease{}, ErrOutOfRange
}

func (a *Allocator) allocateDynamicLocked(rec *leaseRecord, opts AllocateOptions) (Lease, error) {
	family := opts.Family
	if family == FamilyUnspecified {
		family = a.preferredFamily()
	}
	if family == FamilyUnspecified {
		return Lease{}, errors.New("ipam: no address family configured")
	}
	if rec.families[family] {
		return rec.snapshot(), nil
	}
	for _, r := range a.ranges {
		if r.sub.family != family {
			continue
		}
		rel, ok := r.allocateDynamic()
		if !ok {
			continue
		}
		absolute, overflow := r.start.Add(rel)
		if overflow {
			continue
		}
		ip, err := r.sub.ipAt(absolute)
		if err != nil {
			r.release(absolute)
			return Lease{}, err
		}
		rec.ips = append(rec.ips, canonicalIP(ip))
		rec.families[family] = true
		rec.allocs = append(rec.allocs, leaseAllocation{
			rangeIndex: r.index,
			absolute:   absolute,
			family:     family,
		})
		rec.expiresAt = expiryFrom(a.now(), opts.TTL)
		return rec.snapshot(), nil
	}
	return Lease{}, ErrNoIPAvailable
}

func (a *Allocator) preferredFamily() IPFamily {
	hasV4, hasV6 := false, false
	for _, r := range a.ranges {
		switch r.sub.family {
		case FamilyIPv4:
			hasV4 = true
		case FamilyIPv6:
			hasV6 = true
		}
	}
	if hasV4 {
		return FamilyIPv4
	}
	if hasV6 {
		return FamilyIPv6
	}
	return FamilyUnspecified
}

// Release handles a CNI DEL. It returns true when an active lease existed
// and was removed; replaying a delete for an unknown lease is a no-op.
func (a *Allocator) Release(containerID, ifName string) (bool, error) {
	if containerID == "" || ifName == "" {
		return false, errors.New("ipam: ContainerID and IfName are required")
	}
	a.mu.Lock()
	defer a.mu.Unlock()
	key := leaseKey{containerID: containerID, ifName: ifName}
	rec, ok := a.leases[key]
	if !ok {
		return false, nil
	}
	a.removeLeaseLocked(rec)
	delete(a.leases, key)
	return true, nil
}

// removeLeaseLocked returns every bitmap bit held by a lease. The caller
// must hold the lock and is responsible for deleting the map entry.
func (a *Allocator) removeLeaseLocked(rec *leaseRecord) {
	for _, al := range rec.allocs {
		if al.rangeIndex < 0 || al.rangeIndex >= len(a.ranges) {
			continue
		}
		r := a.ranges[al.rangeIndex]
		if r.sub.family != al.family {
			continue
		}
		r.release(al.absolute)
	}
	rec.allocs = nil
	rec.ips = nil
	rec.families = map[IPFamily]bool{}
}

// CleanExpired reclaims leases whose TTL has elapsed and returns the
// number of removed leases.
func (a *Allocator) CleanExpired() int {
	a.mu.Lock()
	defer a.mu.Unlock()
	now := a.now()
	removed := 0
	for key, rec := range a.leases {
		if rec.expiresAt.IsZero() || !now.After(rec.expiresAt) {
			continue
		}
		a.removeLeaseLocked(rec)
		delete(a.leases, key)
		removed++
	}
	return removed
}

// Get returns a copy of the active lease and reports whether it exists.
func (a *Allocator) Get(containerID, ifName string) (Lease, bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	rec, ok := a.leases[leaseKey{containerID: containerID, ifName: ifName}]
	if !ok {
		return Lease{}, false
	}
	if !rec.expiresAt.IsZero() && a.now().After(rec.expiresAt) {
		return Lease{}, false
	}
	return rec.snapshot(), true
}

// RangeStats summarizes one configured range.
type RangeStats struct {
	Index     int
	Subnet    string
	Family    IPFamily
	Size      Uint128
	Reserved  Uint128
	Used      int
	Available Uint128
}

// Stats returns a point-in-time snapshot ordered by range index.
func (a *Allocator) Stats() []RangeStats {
	a.mu.Lock()
	defer a.mu.Unlock()
	stats := make([]RangeStats, 0, len(a.ranges))
	for _, r := range a.ranges {
		reserved := countReserved(r)
		used := r.used.count()
		available := r.length
		available, _ = available.Sub(reserved)
		available, _ = available.Sub(U128From64(uint64(used)))
		stats = append(stats, RangeStats{
			Index:     r.index,
			Subnet:    r.sub.ipnet.String(),
			Family:    r.sub.family,
			Size:      r.length,
			Reserved:  reserved,
			Used:      used,
			Available: available,
		})
	}
	sort.Slice(stats, func(i, j int) bool { return stats[i].Index < stats[j].Index })
	return stats
}

func countReserved(r *addrRange) Uint128 {
	total := Zero128()
	for _, span := range r.reserved {
		spanLen, underflow := span.end.Sub(span.start)
		if underflow {
			continue
		}
		spanLen, _ = spanLen.Inc()
		next, overflow := total.Add(spanLen)
		if overflow {
			return r.length
		}
		total = next
	}
	return total
}
