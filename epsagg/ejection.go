package epsagg

import (
	"sort"
	"time"
)

// routeMarks carries per-endpoint routing annotations produced by the policy.
type routeMarks struct {
	stale           bool
	frozenProtected bool
	panicRetained   bool
	panicScope      string
}

// candidate is one stored endpoint entering the routing policy pipeline.
type candidate struct {
	id    string
	ep    Endpoint
	lease LeaseStatus
}

// panicActive reports whether the healthy ratio is strictly below the
// threshold. The comparison is exact integer arithmetic:
//
//	healthy*100 < thresholdPercent*total
//
// A ratio exactly equal to the threshold (for example 2/4 at 50%) therefore
// does not trigger Panic Mode. An empty scope never panics.
func panicActive(healthy, total, thresholdPercent int) bool {
	if total <= 0 {
		return false
	}
	return healthy*100 < thresholdPercent*total
}

// ejectionCap returns the maximum number of endpoints that may be ejected in
// a scope: floor(total * maxPercent / 100).
func ejectionCap(total, maxPercent int) int {
	if total <= 0 || maxPercent <= 0 {
		return 0
	}
	return total * maxPercent / 100
}

// evaluateScopes computes global and per-region healthy ratios and panic
// decisions over the policy candidates.
func evaluateScopes(candidates []candidate, thresholdPercent int) (PanicStatus, []PanicStatus, map[string][]candidate, bool, map[string]bool) {
	regionMembers := make(map[string][]candidate)
	globalHealthy := 0
	for _, c := range candidates {
		regionMembers[c.ep.Region] = append(regionMembers[c.ep.Region], c)
		if c.ep.Health == HealthHealthy {
			globalHealthy++
		}
	}

	globalTotal := len(candidates)
	globalPanic := panicActive(globalHealthy, globalTotal, thresholdPercent)
	global := PanicStatus{
		Scope:            "global",
		Healthy:          globalHealthy,
		Total:            globalTotal,
		ThresholdPercent: thresholdPercent,
		Active:           globalPanic,
	}

	regions := make([]string, 0, len(regionMembers))
	for region := range regionMembers {
		regions = append(regions, region)
	}
	sort.Strings(regions)

	statuses := make([]PanicStatus, 0, len(regions))
	regionPanic := make(map[string]bool, len(regions))
	for _, region := range regions {
		members := regionMembers[region]
		healthy := 0
		for _, c := range members {
			if c.ep.Health == HealthHealthy {
				healthy++
			}
		}
		active := panicActive(healthy, len(members), thresholdPercent)
		regionPanic[region] = active
		statuses = append(statuses, PanicStatus{
			Scope:            "region:" + region,
			Healthy:          healthy,
			Total:            len(members),
			ThresholdPercent: thresholdPercent,
			Active:           active,
		})
	}

	return global, statuses, regionMembers, globalPanic, regionPanic
}

// planNormalScope applies strict health filtering: only fully healthy
// endpoints stay routed; degraded and unhealthy endpoints are ejected.
func planNormalScope(members []candidate, now time.Time, eject map[string]Ejection) {
	for _, c := range members {
		switch c.ep.Health {
		case HealthHealthy:
			continue
		case HealthDegraded:
			eject[c.id] = newEjection(c, EjectDegraded, false, "", now)
		default:
			eject[c.id] = newEjection(c, EjectUnhealthy, false, "", now)
		}
	}
}

// planPanicScope applies the anti-avalanche Panic Mode policy to one scope:
//
//   - fully healthy endpoints stay at full weight;
//   - partially degraded endpoints are kept as fallback capacity;
//   - unhealthy/unknown endpoints are ejection candidates, but at most
//     ejectionCap(len(members), maxEjectionPercent) are ejected. Candidate
//     selection is deterministic by endpoint id; overflow candidates are
//     retained with PanicRetained marking and reduced weight.
func planPanicScope(members []candidate, scope string, maxEjectionPercent int, now time.Time, eject map[string]Ejection, marks map[string]routeMarks) {
	var bad []candidate
	for _, c := range members {
		switch c.ep.Health {
		case HealthHealthy:
			continue
		case HealthDegraded:
			// Degraded endpoints are the panic-mode fallback capacity; record
			// the relaxing scope for observability.
			mark := marks[c.id]
			mark.panicScope = scope
			marks[c.id] = mark
		default:
			bad = append(bad, c)
		}
	}
	sort.Slice(bad, func(i, j int) bool { return bad[i].id < bad[j].id })

	capacity := ejectionCap(len(members), maxEjectionPercent)
	for index, c := range bad {
		if index < capacity {
			eject[c.id] = newEjection(c, EjectUnhealthy, true, scope, now)
			continue
		}
		mark := marks[c.id]
		mark.panicRetained = true
		mark.panicScope = scope
		marks[c.id] = mark
	}
}

func newEjection(c candidate, reason EjectReason, panic bool, scope string, now time.Time) Ejection {
	return Ejection{
		Key:     c.ep.Key,
		Cluster: c.ep.Cluster,
		Region:  c.ep.Region,
		Zone:    c.ep.Zone,
		Reason:  reason,
		Panic:   panic,
		Scope:   scope,
		At:      now,
	}
}
