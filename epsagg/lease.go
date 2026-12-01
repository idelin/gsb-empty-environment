package epsagg

import "time"

// leaseInfo tracks the heartbeat lease of one member cluster.
type leaseInfo struct {
	lastHeartbeat time.Time
	status        LeaseStatus
	// staleDeadline is lastHeartbeat + LeaseTimeout: the instant the lease
	// is considered timed out.
	staleDeadline time.Time
	// ejectDeadline is staleDeadline + StaleGrace: the instant after which
	// lease-driven ejection is allowed.
	ejectDeadline time.Time
}

// heartbeat renews the lease at at and immediately returns the cluster to
// Active, clearing any stale/grace deadlines.
func (l *leaseInfo) heartbeat(at time.Time) {
	l.lastHeartbeat = at
	l.status = LeaseActive
	l.staleDeadline = time.Time{}
	l.ejectDeadline = time.Time{}
}

// advance evaluates the lease at now and returns the resulting status.
//
// Timeout uses a strict greater-than comparison on the heartbeat age, while
// grace expiry uses greater-than-or-equal on the ejection deadline, so the
// boundary semantics are exact and independent of tick granularity.
func (l *leaseInfo) advance(now time.Time, timeout, grace time.Duration) LeaseStatus {
	switch l.status {
	case LeaseActive:
		if !l.lastHeartbeat.IsZero() && now.Sub(l.lastHeartbeat) > timeout {
			l.status = LeaseStale
			l.staleDeadline = l.lastHeartbeat.Add(timeout)
			l.ejectDeadline = l.staleDeadline.Add(grace)
		}
	case LeaseStale:
		if !l.ejectDeadline.IsZero() && !now.Before(l.ejectDeadline) {
			l.status = LeaseExpired
		}
	case LeaseExpired:
		// Stays expired until a fresh heartbeat renews the lease.
	}
	return l.status
}

// lost reports whether the lease is currently non-Active.
func (l *leaseInfo) lost() bool { return l.status != LeaseActive }
