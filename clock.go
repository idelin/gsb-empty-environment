package tailsampling

import (
	"fmt"
	"sort"
)

type clockConstraint struct {
	parentDomain string
	childDomain  string
	low          int64
	high         int64
	parentSpanID string
	childSpanID  string
	kind         string
}

type rpcPair struct {
	rpcID        string
	client       *Span
	server       *Span
	clientDomain string
	serverDomain string
}

// correctClocksLocked computes one translation per clock domain. All spans in a
// domain receive the same translation, which preserves their relative offsets.
//
// A parent-child edge contributes containment constraints:
//
//	parent.start <= child.start + shift <= child.end + shift <= parent.end
//
// A client/server pair additionally contributes the non-negative network-delay
// invariant:
//
//	client.start <= server.start + shift
//	server.end + shift <= client.end
//
// Both are represented as a feasible interval for off(child)-off(parent). The
// correction used for a newly seen domain is the value in that interval closest
// to the parent's existing offset, i.e. the smallest additional translation.
func (t *Trace) correctClocksLocked() {
	offsets := make(map[string]int64)
	fixed := make(map[string]bool)

	rootDomainOrder := make([]string, 0, len(t.order))
	seenRootDomain := make(map[string]bool)
	for _, id := range t.order {
		span := t.spans[id]
		if span.ParentSpanID == "" {
			if !seenRootDomain[span.ClockDomain] {
				seenRootDomain[span.ClockDomain] = true
				rootDomainOrder = append(rootDomainOrder, span.ClockDomain)
			}
		}
	}

	var constraints []clockConstraint
	for _, id := range t.order {
		child := t.spans[id]
		if child.ParentSpanID == "" {
			continue
		}
		parent, ok := t.spans[child.ParentSpanID]
		if !ok || parent.ClockDomain == child.ClockDomain {
			continue
		}
		lo := parent.StartTime - child.StartTime
		hi := parent.EndTime - child.EndTime
		constraints = append(constraints, clockConstraint{
			parentDomain: parent.ClockDomain,
			childDomain:  child.ClockDomain,
			low:          lo,
			high:         hi,
			parentSpanID: parent.SpanID,
			childSpanID:  child.SpanID,
			kind:         "containment",
		})
	}

	pairs, pairDiagnostics := t.rpcPairsLocked()
	t.currentDiagnostics = append(t.currentDiagnostics, pairDiagnostics...)
	for _, pair := range pairs {
		if pair.clientDomain == pair.serverDomain {
			continue
		}
		lo := pair.client.StartTime - pair.server.StartTime
		hi := pair.client.EndTime - pair.server.EndTime
		constraints = append(constraints, clockConstraint{
			parentDomain: pair.clientDomain,
			childDomain:  pair.serverDomain,
			low:          lo,
			high:         hi,
			parentSpanID: pair.client.SpanID,
			childSpanID:  pair.server.SpanID,
			kind:         "rpc_pair",
		})
	}

	// Choose one reference clock. Prefer a root domain that has an outgoing
	// cross-domain relation (the caller/root side); this makes client/server
	// pair-only traces anchor on the client clock rather than on whichever root
	// happened to arrive first.
	referenceDomain := ""
	referenceSet := false
	for _, domain := range rootDomainOrder {
		if hasOutgoingConstraint(domain, constraints) {
			referenceDomain = domain
			referenceSet = true
			break
		}
	}
	if !referenceSet && len(rootDomainOrder) > 0 {
		referenceDomain = rootDomainOrder[0]
		referenceSet = true
	}
	if !referenceSet && len(constraints) > 0 {
		referenceDomain = constraints[0].parentDomain
		referenceSet = true
	}
	if !referenceSet && len(t.order) > 0 {
		referenceDomain = t.spans[t.order[0]].ClockDomain
	}
	offsets[referenceDomain] = 0
	fixed[referenceDomain] = true

	// Propagate intervals from the known root domains. The number of passes is
	// bounded by the number of spans; conflicting constraints produce a
	// diagnostic rather than an unbounded correction loop.
	maxPasses := len(t.spans) + 1
	for pass := 0; pass < maxPasses; pass++ {
		changed := false
		for _, constraint := range constraints {
			parentOffset, ok := offsets[constraint.parentDomain]
			if !ok {
				continue
			}
			childOffset, assigned := offsets[constraint.childDomain]
			if !assigned {
				offsets[constraint.childDomain] = parentOffset + chooseDelta(constraint.low, constraint.high)
				changed = true
				continue
			}
			delta := childOffset - parentOffset
			if delta < constraint.low {
				if fixed[constraint.childDomain] {
					t.clockConstraintDiagnostic(constraint)
					continue
				}
				offsets[constraint.childDomain] = parentOffset + constraint.low
				changed = true
			} else if delta > constraint.high {
				if fixed[constraint.childDomain] {
					t.clockConstraintDiagnostic(constraint)
					continue
				}
				offsets[constraint.childDomain] = parentOffset + constraint.high
				changed = true
			}
		}
		if !changed {
			break
		}
	}

	for _, id := range t.order {
		domain := t.spans[id].ClockDomain
		if _, ok := offsets[domain]; !ok {
			offsets[domain] = 0
		}
	}

	for _, id := range t.order {
		span := t.spans[id]
		offset := offsets[span.ClockDomain]
		span.ClockOffset = offset
		span.CorrectedStartTime = span.StartTime + offset
		span.CorrectedEndTime = span.EndTime + offset
	}

	t.domainOffsets = offsets
	t.rootDomains = fixed

	// Emit correction diagnostics deterministically by domain name.
	domainNames := make([]string, 0, len(offsets))
	for domain := range offsets {
		domainNames = append(domainNames, domain)
	}
	sort.Strings(domainNames)
	for _, domain := range domainNames {
		offset := offsets[domain]
		if offset == 0 {
			continue
		}
		spanID := ""
		for _, id := range t.order {
			if t.spans[id].ClockDomain == domain {
				spanID = id
				break
			}
		}
		t.currentDiagnostics = append(t.currentDiagnostics, Diagnostic{
			Code:     DiagnosticClockSkewCorrected,
			Severity: SeverityInfo,
			TraceID:  t.TraceID,
			SpanID:   spanID,
			Message:  fmt.Sprintf("clock domain %q corrected by %d ns to fit the trace topology", domain, offset),
		})
	}

	// Verify and diagnose every edge after translation. A feasible interval is
	// guaranteed to satisfy this check; conflicting domains are surfaced.
	for _, constraint := range constraints {
		parent, parentOK := t.spans[constraint.parentSpanID]
		child, childOK := t.spans[constraint.childSpanID]
		if !parentOK || !childOK {
			continue
		}
		if child.CorrectedStartTime < parent.CorrectedStartTime || child.CorrectedEndTime > parent.CorrectedEndTime {
			t.clockConstraintDiagnostic(constraint)
		}
	}

	for _, id := range t.order {
		child := t.spans[id]
		if child.ParentSpanID == "" {
			continue
		}
		parent, ok := t.spans[child.ParentSpanID]
		if !ok {
			continue
		}
		if child.CorrectedStartTime < parent.CorrectedStartTime || child.CorrectedEndTime > parent.CorrectedEndTime {
			t.currentDiagnostics = append(t.currentDiagnostics, Diagnostic{
				Code:         DiagnosticContainmentViolated,
				Severity:     SeverityWarning,
				TraceID:      t.TraceID,
				SpanID:       child.SpanID,
				ParentSpanID: parent.SpanID,
				Message:      "corrected child interval is not contained in its parent interval",
			})
		}
	}

	for _, pair := range pairs {
		serverStart := pair.server.CorrectedStartTime
		clientStart := pair.client.CorrectedStartTime
		serverEnd := pair.server.CorrectedEndTime
		clientEnd := pair.client.CorrectedEndTime
		if serverStart < clientStart || serverEnd > clientEnd {
			t.currentDiagnostics = append(t.currentDiagnostics, Diagnostic{
				Code:         DiagnosticRPCInfeasible,
				Severity:     SeverityWarning,
				TraceID:      t.TraceID,
				SpanID:       pair.server.SpanID,
				ParentSpanID: pair.client.SpanID,
				Message:      fmt.Sprintf("RPC pair %q cannot satisfy non-negative request/response delay after correction", pair.rpcID),
			})
		}
	}

	t.currentDiagnostics = dedupeDiagnostics(t.currentDiagnostics)
}

func (t *Trace) clockConstraintDiagnostic(c clockConstraint) {
	code := DiagnosticClockSkewInfeasible
	message := "clock-domain constraints are not jointly satisfiable"
	if c.kind == "rpc_pair" {
		code = DiagnosticRPCInfeasible
		message = "client/server pair violates the non-negative network-delay invariant"
	}
	if c.low > c.high && c.kind == "containment" {
		message = "child span is too long to fit inside its parent after clock correction"
	}
	t.currentDiagnostics = append(t.currentDiagnostics, Diagnostic{
		Code:         code,
		Severity:     SeverityWarning,
		TraceID:      t.TraceID,
		SpanID:       c.childSpanID,
		ParentSpanID: c.parentSpanID,
		Message:      message,
	})
}

func (t *Trace) rpcPairsLocked() ([]rpcPair, []Diagnostic) {
	clients := make(map[string][]*Span)
	servers := make(map[string][]*Span)
	rpcIDs := make(map[string]struct{})
	for _, id := range t.order {
		span := t.spans[id]
		if span.RPCID == "" {
			continue
		}
		switch span.Kind {
		case KindClient:
			clients[span.RPCID] = append(clients[span.RPCID], span)
			rpcIDs[span.RPCID] = struct{}{}
		case KindServer:
			servers[span.RPCID] = append(servers[span.RPCID], span)
			rpcIDs[span.RPCID] = struct{}{}
		}
	}

	ids := make([]string, 0, len(rpcIDs))
	for rpcID := range rpcIDs {
		ids = append(ids, rpcID)
	}
	sort.Strings(ids)

	var pairs []rpcPair
	var diagnostics []Diagnostic
	for _, rpcID := range ids {
		clientList := clients[rpcID]
		serverList := servers[rpcID]
		if len(clientList) == 1 && len(serverList) == 1 {
			pairs = append(pairs, rpcPair{
				rpcID:        rpcID,
				client:       clientList[0],
				server:       serverList[0],
				clientDomain: clientList[0].ClockDomain,
				serverDomain: serverList[0].ClockDomain,
			})
			continue
		}
		if len(clientList) > 1 || len(serverList) > 1 {
			spanID := ""
			if len(clientList) > 0 {
				spanID = clientList[0].SpanID
			} else if len(serverList) > 0 {
				spanID = serverList[0].SpanID
			}
			diagnostics = append(diagnostics, Diagnostic{
				Code:     DiagnosticRPCAmbiguous,
				Severity: SeverityWarning,
				TraceID:  t.TraceID,
				SpanID:   spanID,
				Message:  fmt.Sprintf("RPC id %q has %d client and %d server spans; pair was not used for clock correction", rpcID, len(clientList), len(serverList)),
			})
		}
	}
	return pairs, diagnostics
}

func chooseDelta(low, high int64) int64 {
	if low > high {
		// No feasible translation exists. Align the child's start with the
		// parent start; the verification pass will emit a warning.
		return low
	}
	if low > 0 {
		return low
	}
	if high < 0 {
		return high
	}
	return 0
}

func hasOutgoingConstraint(domain string, constraints []clockConstraint) bool {
	for _, constraint := range constraints {
		if constraint.parentDomain == domain && constraint.childDomain != domain {
			return true
		}
	}
	return false
}

func dedupeDiagnostics(in []Diagnostic) []Diagnostic {
	if len(in) < 2 {
		return in
	}
	seen := make(map[string]struct{}, len(in))
	out := in[:0]
	for _, diagnostic := range in {
		key := diagnostic.Code + "\x00" + diagnostic.SpanID + "\x00" + diagnostic.ParentSpanID
		if _, ok := seen[key]; ok {
			continue
		}
		seen[key] = struct{}{}
		out = append(out, diagnostic)
	}
	return out
}
