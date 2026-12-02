package ripng

import (
	"net/netip"
	"sort"
	"time"
)

func sortStrings(s []string) { sort.Strings(s) }

// advertisedRoute is the result of applying per-interface advertisement
// policy to one table entry.
type advertisedRoute struct {
	key     string
	prefix  netip.Prefix
	tag     uint16
	metric  byte
	nextHop netip.Addr // zero Addr means "use the packet originator"
}

// selectAdvertisements applies split horizon and poison reverse for the
// given outgoing interface and returns the routes to advertise in
// deterministic prefix order.
//
// Policy (RFC 2080 section 2.1.3):
//   - connected routes are always advertised with metric 1;
//   - a RIP route learned on the same interface is omitted under plain
//     split horizon, advertised as metric 16 under poison reverse, or
//     advertised unchanged when split horizon is disabled;
//   - routes learned on other interfaces are advertised unchanged,
//     including metric-16 unreachable entries;
//   - a Next-Hop RTE is only emitted for a link-local next hop that is
//     reachable on the outgoing link. A next hop learned on any other
//     interface is link-local scoped and therefore reset to the packet
//     originator (scope switch at the interface boundary).
func (e *Engine) selectAdvertisements(iface *interfaceState, only map[string]struct{}) []advertisedRoute {
	keys := make([]string, 0, len(e.routes))
	for key := range e.routes {
		if only != nil {
			if _, ok := only[key]; !ok {
				continue
			}
		}
		keys = append(keys, key)
	}
	sortStrings(keys)

	out := make([]advertisedRoute, 0, len(keys))
	originator := iface.cfg.LinkLocal

	for _, key := range keys {
		re := e.routes[key]

		if re.Source == SourceConnected {
			out = append(out, advertisedRoute{
				key:    key,
				prefix: re.Prefix,
				tag:    re.Tag,
				metric: 1,
			})
			continue
		}

		sameInterface := re.IfName == iface.cfg.Name
		if sameInterface {
			switch {
			case iface.cfg.PoisonReverse:
				// Poison reverse: advertise back as unreachable. An
				// unreachable route must not name a concrete next hop.
				out = append(out, advertisedRoute{
					key:    key,
					prefix: re.Prefix,
					tag:    re.Tag,
					metric: Infinity,
				})
				continue
			case iface.cfg.SplitHorizon:
				// Plain split horizon: do not echo the route back.
				continue
			}
		}

		adv := advertisedRoute{
			key:    key,
			prefix: re.Prefix,
			tag:    re.Tag,
			metric: re.Metric,
		}
		if re.Metric < Infinity && sameInterface &&
			isLinkLocalUnicast(re.NextHop) && re.NextHop != originator {
			adv.nextHop = re.NextHop
		}
		out = append(out, adv)
	}
	return out
}

// buildEntries groups advertisements by effective next hop and emits a
// Next-Hop RTE whenever the scope changes, mirroring the RFC 2080 rule
// that a Next-Hop RTE applies to all following route RTEs until the next
// Next-Hop RTE. A zero next hop denotes originator scope; an explicit
// unspecified-address RTE (::) is emitted when returning from a named
// next hop to originator scope.
func buildEntries(routes []advertisedRoute) []Entry {
	entries := make([]Entry, 0, len(routes))
	currentIsOriginator := true

	for i := range routes {
		ar := &routes[i]
		switch {
		case !ar.nextHop.IsValid():
			if !currentIsOriginator {
				entries = append(entries, NextHopRTE(netip.IPv6Unspecified()))
				currentIsOriginator = true
			}
		default:
			if currentIsOriginator || entries[len(entries)-1].NextHop != ar.nextHop {
				entries = append(entries, NextHopRTE(ar.nextHop))
				currentIsOriginator = false
			}
		}
		entries = append(entries, RouteRTE(ar.prefix, ar.tag, ar.metric))
	}
	return entries
}

// marshalDatagrams splits entries into minimum-MTU-sized response
// messages preserving Next-Hop scope across fragments.
func marshalDatagrams(entries []Entry) ([]*Message, error) {
	msgs, err := SplitDatagrams(CommandResponse, entries)
	if err != nil {
		return nil, err
	}
	return msgs, nil
}

// BuildFullResponse constructs the regular periodic full-table response
// for ifName, split into as many datagrams as required. Sending a full
// update clears the triggered-update state of the interface.
func (e *Engine) BuildFullResponse(ifName string) ([]*Message, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	iface, ok := e.ifaces[ifName]
	if !ok {
		return nil, ErrUnknownInterface
	}
	routes := e.selectAdvertisements(iface, nil)
	if len(routes) == 0 {
		return nil, nil
	}
	msgs, err := marshalDatagrams(buildEntries(routes))
	if err != nil {
		return nil, err
	}
	iface.lastFullUpdate = e.clock.Now()
	iface.pending = false
	iface.pendingAt = zeroTime()
	iface.changed = make(map[string]struct{})
	return msgs, nil
}

// DueTriggeredUpdates returns every debounced triggered update whose
// jittered due time has been reached.
//
// Suppression (RFC 2453 section 3.10.2): a triggered update is dropped
// when it falls inside SuppressWindow after a regular full update, since
// the periodic update will carry the same information. Otherwise a
// partial response containing only the changed prefixes is produced and
// the pending state is cleared.
func (e *Engine) DueTriggeredUpdates() ([]TriggeredUpdate, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	now := e.clock.Now()
	names := make([]string, 0, len(e.ifaces))
	for name := range e.ifaces {
		names = append(names, name)
	}
	sortStrings(names)

	var out []TriggeredUpdate
	for _, name := range names {
		iface := e.ifaces[name]
		if !iface.pending || iface.pendingAt.IsZero() || now.Before(iface.pendingAt) {
			continue
		}

		// Consume the pending flag regardless of suppression.
		iface.pending = false
		iface.pendingAt = zeroTime()

		if !iface.lastFullUpdate.IsZero() &&
			now.Sub(iface.lastFullUpdate) < e.timers.SuppressWindow {
			// Keep the changed set: the next regular full update carries
			// every route anyway.
			continue
		}

		routes := e.selectAdvertisements(iface, iface.changed)
		// Prefixes physically deleted while pending can no longer be
		// advertised; their keys simply do not resolve.
		iface.changed = make(map[string]struct{})
		if len(routes) == 0 {
			continue
		}
		msgs, err := marshalDatagrams(buildEntries(routes))
		if err != nil {
			return nil, err
		}
		out = append(out, TriggeredUpdate{IfName: name, Messages: msgs})
	}
	return out, nil
}

// PendingTriggeredAt reports the scheduled due time of the triggered
// update on ifName. The boolean is false when no update is pending.
func (e *Engine) PendingTriggeredAt(ifName string) (time.Time, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	iface, ok := e.ifaces[ifName]
	if !ok || !iface.pending {
		return time.Time{}, false
	}
	return iface.pendingAt, true
}

// HandleRequest processes a RIPng request. Only the whole-table request
// (a single ::/0 RTE with metric 16) is supported; the returned messages
// constitute the full response to send back to the requester.
func (e *Engine) HandleRequest(ifName string, packet []byte) ([]*Message, error) {
	e.mu.Lock()
	defer e.mu.Unlock()

	iface, ok := e.ifaces[ifName]
	if !ok {
		return nil, ErrUnknownInterface
	}
	msg, err := Parse(packet)
	if err != nil {
		return nil, err
	}
	if msg.Command != CommandRequest {
		return nil, ErrUnsupportedCommand
	}
	wholeTable := len(msg.Entries) == 1 &&
		msg.Entries[0].Kind == KindRoute &&
		msg.Entries[0].Prefix == netip.MustParsePrefix("::/0") &&
		msg.Entries[0].Metric == Infinity
	if !wholeTable {
		return nil, ErrPartialRequest
	}

	routes := e.selectAdvertisements(iface, nil)
	if len(routes) == 0 {
		return nil, nil
	}
	return marshalDatagrams(buildEntries(routes))
}
