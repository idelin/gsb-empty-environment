package ripng

import (
	"net/netip"
	"time"
)

// HandleResponse processes an inbound RIPng response datagram. src is the
// IPv6 source address of the carrying UDP packet and must be link-local.
// It returns the normalized prefixes whose state actually changed, which
// is convenient for test assertions.
func (e *Engine) HandleResponse(ifName string, src netip.Addr, packet []byte) ([]netip.Prefix, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	iface, ok := e.ifaces[ifName]
	if !ok {
		return nil, ErrUnknownInterface
	}
	if !isLinkLocalUnicast(src) {
		return nil, ErrInvalidSource
	}
	for _, other := range e.ifaces {
		if other.cfg.LinkLocal == src {
			return nil, ErrOwnAddress
		}
	}

	msg, err := Parse(packet)
	if err != nil {
		return nil, err
	}
	if msg.Command != CommandResponse {
		return nil, ErrNotResponse
	}
	learned, err := msg.Resolve(src)
	if err != nil {
		return nil, err
	}

	now := e.clock.Now()
	var changed []netip.Prefix
	for i := range learned {
		lr := &learned[i]
		if e.applyLearnedLocked(iface, lr, now) {
			changed = append(changed, lr.Prefix)
		}
	}
	return changed, nil
}

// applyLearnedLocked runs the Bellman-Ford decision for one learned route.
func (e *Engine) applyLearnedLocked(iface *interfaceState, lr *LearnedRoute, now time.Time) bool {
	key := lr.Prefix.String()
	cost := addMetric(lr.Metric)

	existing := e.routes[key]

	// Unknown prefix: never install an unreachable (ghost) route.
	if existing == nil {
		if cost >= Infinity {
			return false
		}
		e.routes[key] = &routeEntry{Route: Route{
			Prefix:    lr.Prefix,
			Tag:       lr.Tag,
			Metric:    cost,
			NextHop:   lr.NextHop,
			IfName:    iface.cfg.Name,
			Source:    SourceRIP,
			State:     StateReachable,
			TimeoutAt: now.Add(e.timers.Timeout),
			UpdatedAt: now,
		}}
		e.markChangedLocked(key)
		return true
	}

	// Connected routes have higher precedence; RIP can neither replace nor
	// invalidate them.
	if existing.Source != SourceRIP {
		return false
	}

	sameGateway := existing.NextHop == lr.NextHop && existing.IfName == iface.cfg.Name

	switch {
	case sameGateway && cost >= Infinity:
		// The gateway currently in use declares the prefix unreachable.
		if existing.State == StateInvalid {
			return false
		}
		e.invalidateLocked(existing, now)
		e.markChangedLocked(key)
		return true

	case sameGateway:
		// Refresh from the gateway currently in use. A reachable update
		// also resurrects an entry that was already in garbage collection.
		metricChanged := existing.Metric != cost || existing.Tag != lr.Tag
		stateChanged := existing.State != StateReachable
		existing.Tag = lr.Tag
		existing.Metric = cost
		existing.State = StateReachable
		existing.TimeoutAt = now.Add(e.timers.Timeout)
		existing.GCAt = time.Time{}
		existing.UpdatedAt = now
		if metricChanged || stateChanged {
			e.markChangedLocked(key)
			return true
		}
		return false

	default:
		// A different gateway. Unreachable announcements never remove a
		// working alternative path and equal-cost alternatives are not
		// installed (strictly-better route only).
		if cost >= Infinity || cost >= existing.Metric {
			return false
		}
		existing.Tag = lr.Tag
		existing.Metric = cost
		existing.NextHop = lr.NextHop
		existing.IfName = iface.cfg.Name
		existing.State = StateReachable
		existing.TimeoutAt = now.Add(e.timers.Timeout)
		existing.GCAt = time.Time{}
		existing.UpdatedAt = now
		e.markChangedLocked(key)
		return true
	}
}

// invalidateLocked moves a reachable route to the invalid state: metric 16,
// timeout timer cleared and the 120 s garbage-collection timer started.
func (e *Engine) invalidateLocked(re *routeEntry, now time.Time) {
	re.Metric = Infinity
	re.State = StateInvalid
	re.TimeoutAt = time.Time{}
	re.GCAt = now.Add(e.timers.GarbageCollection)
	re.UpdatedAt = now
}

// Tick evaluates all timers against the injected clock and applies the
// resulting state transitions:

//   - reachable RIP routes whose 180 s Timeout fired become invalid
//     (metric 16) and start garbage collection;
//   - invalid routes whose 120 s Garbage-Collection timer fired are
//     physically removed from the table.
//
// Timeout transitions arm a debounced triggered update so that the
// unreachable prefix is propagated promptly. The returned events describe
// every transition in prefix order.
func (e *Engine) Tick() []Event {
	e.mu.Lock()
	defer e.mu.Unlock()

	now := e.clock.Now()
	var events []Event

	keys := make([]string, 0, len(e.routes))
	for k := range e.routes {
		keys = append(keys, k)
	}
	sortStrings(keys)

	for _, key := range keys {
		re := e.routes[key]
		switch {
		case re.State == StateReachable && re.Source == SourceRIP && !re.TimeoutAt.IsZero() && !now.Before(re.TimeoutAt):
			e.invalidateLocked(re, now)
			e.markChangedLocked(key)
			events = append(events, Event{
				Type:    EventTimeout,
				Prefix:  re.Prefix,
				IfName:  re.IfName,
				NextHop: re.NextHop,
			})
		case re.State == StateInvalid && !re.GCAt.IsZero() && !now.Before(re.GCAt):
			delete(e.routes, key)
			events = append(events, Event{
				Type:    EventGarbageCollected,
				Prefix:  re.Prefix,
				IfName:  re.IfName,
				NextHop: re.NextHop,
			})
		}
	}
	return events
}

// addMetric applies the receiving router's hop increment and saturates at
// the 16-hop infinity instead of overflowing.
func addMetric(metric byte) byte {
	if metric >= Infinity {
		return Infinity
	}
	cost := int(metric) + 1
	if cost > Infinity {
		return Infinity
	}
	return byte(cost)
}

func zeroTime() time.Time { return time.Time{} }

func normalizePrefix(prefix netip.Prefix) (netip.Prefix, error) {
	if !prefix.IsValid() || prefix.Addr().Is4() || prefix.Addr().Is4In6() {
		return netip.Prefix{}, ErrInvalidPrefix
	}
	return prefix.Masked(), nil
}

// markChangedLocked records the changed route keys on every interface and
// arms a debounced triggered update. Repeated changes while an update is
// already pending are coalesced: the scheduled instant is not pushed out.
func (e *Engine) markChangedLocked(keys ...string) {
	now := e.clock.Now()
	for _, iface := range e.ifaces {
		for _, key := range keys {
			iface.changed[key] = struct{}{}
		}
		iface.pending = true
		if !iface.pendingAt.IsZero() {
			continue
		}
		span := int64(e.timers.TriggerMax - e.timers.TriggerMin)
		jitter := int64(0)
		if span > 0 {
			jitter = e.rng.Int63n(span + 1)
		}
		iface.pendingAt = now.Add(e.timers.TriggerMin + time.Duration(jitter))
	}
}
