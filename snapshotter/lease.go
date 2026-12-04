package snapshotter

import (
	"fmt"
	"sort"
	"time"
)

// CreateLease creates a lease that remains active until expiresAt. A zero
// expiresAt creates a lease without automatic expiry. Optional label maps are
// merged in order.
func (s *Snapshotter) CreateLease(id string, expiresAt time.Time, labels ...map[string]string) (*Lease, error) {
	if id == "" {
		return nil, invalidArgument("lease id must not be empty")
	}

	now := s.clock()
	merged := make(map[string]string)
	for _, labelSet := range labels {
		for name, value := range labelSet {
			if name == "" {
				return nil, invalidArgument("lease label name must not be empty")
			}
			merged[name] = value
		}
	}

	s.mu.Lock()
	defer s.mu.Unlock()

	if s.leases[id] != nil {
		return nil, fmt.Errorf("%w: lease %q", ErrAlreadyExists, id)
	}
	lease := &Lease{
		ID:        id,
		CreatedAt: now,
		ExpiresAt: expiresAt,
		Labels:    copyLabels(merged),
	}
	s.leases[id] = lease
	cloned := cloneLease(lease)
	return &cloned, nil
}

// CreateLeaseWithLabels is the non-variadic lease constructor.
func (s *Snapshotter) CreateLeaseWithLabels(id string, expiresAt time.Time, labels map[string]string) (*Lease, error) {
	return s.CreateLease(id, expiresAt, labels)
}

// CreateLeaseTTL creates a lease relative to the Snapshotter's clock.
func (s *Snapshotter) CreateLeaseTTL(id string, ttl time.Duration, labels ...map[string]string) (*Lease, error) {
	var expiresAt time.Time
	if ttl > 0 {
		expiresAt = s.clock().Add(ttl)
	}
	return s.CreateLease(id, expiresAt, labels...)
}

// RenewLease replaces a lease's expiry time. Expired leases that have not yet
// been expired by GC or ExpireLeases may be renewed.
func (s *Snapshotter) RenewLease(id string, expiresAt time.Time) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	lease := s.leases[id]
	if lease == nil {
		return fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	lease.ExpiresAt = expiresAt
	return nil
}

// GetLease returns a copy of lease metadata.
func (s *Snapshotter) GetLease(id string) (Lease, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	lease := s.leases[id]
	if lease == nil {
		return Lease{}, fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	return cloneLease(lease), nil
}

// Lease is an alias for GetLease.
func (s *Snapshotter) Lease(id string) (Lease, error) {
	return s.GetLease(id)
}

// Leases returns all leases, including expired leases not yet collected.
func (s *Snapshotter) Leases() []Lease {
	s.mu.Lock()
	defer s.mu.Unlock()

	return s.sortedLeasesLocked(false, s.clock())
}

// ActiveLeases returns leases that are active at now (or at the configured
// clock when now is omitted).
func (s *Snapshotter) ActiveLeases(now ...time.Time) []Lease {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.sortedLeasesLocked(true, pickNow(s.clock, now))
}

// DeleteLease removes a lease immediately and clears its snapshot
// associations. Associated snapshots become unreachable unless a gc.ref
// label protects them; call GC to perform the actual removal.
func (s *Snapshotter) DeleteLease(id string) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	if s.leases[id] == nil {
		return fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	delete(s.leases, id)
	s.clearLeaseAssociationsLocked(map[string]bool{id: true})
	return nil
}

// DeleteLeaseAndGC deletes a lease and immediately collects unreachable
// snapshots.
func (s *Snapshotter) DeleteLeaseAndGC(id string, now ...time.Time) (*GCResult, error) {
	if err := s.DeleteLease(id); err != nil {
		return nil, err
	}
	return s.GC(now...)
}

// ExpireLeases removes all leases whose expiry is at or before now. It does
// not remove snapshots; use GC to collect newly unreachable snapshots. When
// now is omitted the configured clock is used.
func (s *Snapshotter) ExpireLeases(now ...time.Time) []string {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.expireLeasesLocked(pickNow(s.clock, now))
}

// ExpireAndGC expires due leases and immediately runs garbage collection.
func (s *Snapshotter) ExpireAndGC(now ...time.Time) (*GCResult, error) {
	return s.GC(now...)
}

// UpdateLeaseLabels merges labels into a lease. An empty value removes the
// corresponding label.
func (s *Snapshotter) UpdateLeaseLabels(id string, labels map[string]string) error {
	s.mu.Lock()
	defer s.mu.Unlock()

	lease := s.leases[id]
	if lease == nil {
		return fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	if err := validateLabelNames(labels); err != nil {
		return err
	}
	if len(labels) > 0 && lease.Labels == nil {
		lease.Labels = make(map[string]string)
	}
	for name, value := range labels {
		if value == "" {
			delete(lease.Labels, name)
			continue
		}
		lease.Labels[name] = value
	}
	return nil
}

// SetLeaseLabel sets one lease label. An empty value removes the label.
func (s *Snapshotter) SetLeaseLabel(id, name, value string) error {
	if name == "" {
		return invalidArgument("lease label name must not be empty")
	}
	return s.UpdateLeaseLabels(id, map[string]string{name: value})
}

// LeaseLabels returns a copy of a lease's labels.
func (s *Snapshotter) LeaseLabels(id string) (map[string]string, error) {
	s.mu.Lock()
	defer s.mu.Unlock()

	lease := s.leases[id]
	if lease == nil {
		return nil, fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	return copyLabels(lease.Labels), nil
}

// AssociateLease attaches a snapshot to an active lease. A snapshot has one
// lease association; assigning another active lease replaces the previous
// association.
func (s *Snapshotter) AssociateLease(key, leaseID string) error {
	if leaseID == "" {
		return invalidArgument("lease id must not be empty")
	}

	now := s.clock()
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	if err := s.requireActiveLeaseLocked(leaseID, now); err != nil {
		return err
	}
	record.LeaseID = leaseID
	record.UpdatedAt = now
	return nil
}

// SetLease is an alias for AssociateLease.
func (s *Snapshotter) SetLease(key, leaseID string) error {
	return s.AssociateLease(key, leaseID)
}

// DisassociateLease removes a snapshot's lease association.
func (s *Snapshotter) DisassociateLease(key string) error {
	now := s.clock()
	s.mu.Lock()
	defer s.mu.Unlock()

	record := s.aliases[key]
	if record == nil {
		return fmt.Errorf("%w: snapshot %q", ErrNotFound, key)
	}
	record.LeaseID = ""
	record.UpdatedAt = now
	return nil
}

func (s *Snapshotter) requireActiveLeaseLocked(id string, now time.Time) error {
	lease := s.leases[id]
	if lease == nil {
		return fmt.Errorf("%w: lease %q", ErrLeaseNotFound, id)
	}
	if !lease.ActiveAt(now) {
		return fmt.Errorf("%w: lease %q", ErrLeaseExpired, id)
	}
	return nil
}

func (s *Snapshotter) expireLeasesLocked(now time.Time) []string {
	expired := make([]string, 0)
	for id, lease := range s.leases {
		if !lease.ActiveAt(now) {
			expired = append(expired, id)
			delete(s.leases, id)
		}
	}
	sort.Strings(expired)
	if len(expired) > 0 {
		ids := make(map[string]bool, len(expired))
		for _, id := range expired {
			ids[id] = true
		}
		s.clearLeaseAssociationsLocked(ids)
	}
	return expired
}

func (s *Snapshotter) clearLeaseAssociationsLocked(leaseIDs map[string]bool) {
	for _, record := range s.byID {
		if leaseIDs[record.LeaseID] {
			record.LeaseID = ""
			record.UpdatedAt = s.clock()
		}
	}
}

func (s *Snapshotter) sortedLeasesLocked(activeOnly bool, now time.Time) []Lease {
	ids := make([]string, 0, len(s.leases))
	for id, lease := range s.leases {
		if activeOnly && !lease.ActiveAt(now) {
			continue
		}
		ids = append(ids, id)
	}
	sort.Strings(ids)
	result := make([]Lease, 0, len(ids))
	for _, id := range ids {
		result = append(result, cloneLease(s.leases[id]))
	}
	return result
}

func pickNow(clock func() time.Time, supplied []time.Time) time.Time {
	if len(supplied) > 0 {
		return supplied[0]
	}
	return clock()
}
