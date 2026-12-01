package mvkv

import (
	"sort"
	"time"
)

// Grant creates a lease that expires ttlSeconds after the latest KeepAlive (or
// grant). The minimum supported TTL is one second.
func (e *Engine) Grant(ttlSeconds int64) (*Lease, error) {
	if ttlSeconds < 1 {
		ttlSeconds = 1
	}
	e.mu.Lock()
	defer e.mu.Unlock()

	e.nextLease++
	now := timeNow()
	l := &Lease{
		ID:        e.nextLease,
		TTL:       ttlSeconds,
		GrantedAt: now,
		Expiry:    now.Add(time.Duration(ttlSeconds) * time.Second),
	}
	e.leases[l.ID] = l
	e.signal()
	return cloneLease(l), nil
}

// KeepAlive extends the lease deadline by its TTL. It returns ErrLeaseNotFound
// if the lease never existed or has already expired / been revoked.
func (e *Engine) KeepAlive(leaseID int64) (*Lease, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	l, ok := e.leases[leaseID]
	if !ok {
		return nil, ErrLeaseNotFound
	}
	// Holding the write lock guarantees that evictExpired cannot revoke the
	// lease concurrently: renewal and eviction are strictly mutually
	// exclusive.
	l.Expiry = timeNow().Add(time.Duration(l.TTL) * time.Second)
	e.signal()
	return cloneLease(l), nil
}

// Revoke immediately removes the lease and atomically deletes every key
// attached to it inside a single new revision. A missing lease returns
// ErrLeaseNotFound without consuming a revision.
func (e *Engine) Revoke(leaseID int64) (*DeleteResponse, error) {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.leases[leaseID]; !ok {
		return nil, ErrLeaseNotFound
	}
	return e.revokeLocked(leaseID), nil
}

// revokeLocked performs the cascade delete. Caller must hold e.mu in write
// mode and must have verified the lease exists.
func (e *Engine) revokeLocked(leaseID int64) *DeleteResponse {
	rev := e.advance()
	resp := &DeleteResponse{Revision: rev}

	keys := make([]string, 0, len(e.leaseKeys[leaseID]))
	for ks := range e.leaseKeys[leaseID] {
		keys = append(keys, ks)
	}
	sort.Strings(keys)

	for _, ks := range keys {
		old, ok := e.kv[ks]
		if !ok || old.Lease != leaseID {
			// Defensive: attachment sets are maintained under the engine
			// lock, so every attached key must still be live and bound.
			continue
		}
		prev := old.clone()
		delete(e.kv, ks)

		dead := old.clone()
		dead.ModRevision = rev
		ev := &Event{Type: EventDelete, Kv: dead, PrevKv: prev}
		e.history[rev] = append(e.history[rev], ev)
		resp.Deleted++
		resp.PrevKvs = append(resp.PrevKvs, prev)
	}

	delete(e.leaseKeys, leaseID)
	delete(e.leases, leaseID)

	if len(keys) > 0 {
		e.dispatch(rev, e.history[rev])
	}
	return resp
}

// Leases returns copies of all currently live leases, ordered by ID.
func (e *Engine) Leases() []*Lease {
	e.mu.RLock()
	defer e.mu.RUnlock()
	ids := make([]int64, 0, len(e.leases))
	for id := range e.leases {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	out := make([]*Lease, 0, len(ids))
	for _, id := range ids {
		out = append(out, cloneLease(e.leases[id]))
	}
	return out
}

// expiryLoop is the single goroutine allowed to expire leases. Because both
// this loop and KeepAlive acquire the same write lock, lease renewal and lease
// eviction can never interleave for the same lease.
func (e *Engine) expiryLoop() {
	for {
		e.mu.RLock()
		var wait time.Duration
		if len(e.leases) == 0 {
			wait = 0
		} else {
			soonest := time.Time{}
			for _, l := range e.leases {
				if soonest.IsZero() || l.Expiry.Before(soonest) {
					soonest = l.Expiry
				}
			}
			wait = time.Until(soonest)
			if wait < 0 {
				wait = 0
			}
		}
		e.mu.RUnlock()

		if wait <= 0 {
			// No leases: park until a grant or the engine stops.
			select {
			case <-e.stopC:
				return
			case <-e.wake:
				continue
			}
		}

		timer := time.NewTimer(wait)
		select {
		case <-e.stopC:
			timer.Stop()
			return
		case <-e.wake:
			// A grant/keepalive changed deadlines; recompute.
			if !timer.Stop() {
				<-timer.C
			}
			continue
		case <-timer.C:
			e.evictExpired()
		}
	}
}

// evictExpired revokes every lease whose deadline has passed. Each lease
// produces its own revision; leases are revoked in ascending ID order so event
// ordering is deterministic.
func (e *Engine) evictExpired() {
	e.mu.Lock()
	defer e.mu.Unlock()

	now := timeNow()
	expired := make([]int64, 0)
	for id, l := range e.leases {
		if !l.Expiry.After(now) {
			expired = append(expired, id)
		}
	}
	sort.Slice(expired, func(i, j int) bool { return expired[i] < expired[j] })
	for _, id := range expired {
		if _, ok := e.leases[id]; ok {
			e.revokeLocked(id)
		}
	}
}

func cloneLease(l *Lease) *Lease {
	if l == nil {
		return nil
	}
	cp := *l
	return &cp
}

// timeNow is indirected so tests can exercise expiry deterministically.
var timeNow = time.Now
