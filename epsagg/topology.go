package epsagg

import "sort"

// TierFor classifies an endpoint against a query locality.
func TierFor(ep Endpoint, loc Locality) TopologyTier {
	if loc.Region != "" && ep.Region == loc.Region {
		if loc.Zone != "" && ep.Zone == loc.Zone {
			return TierSameAZ
		}
		return TierSameRegion
	}
	return TierCrossRegion
}

// effectiveWeight computes the deterministic integer weight of a routed
// endpoint for a topology tier. The formula is
//
//	baseWeight * tierCoefficient * healthPercent / 10000
//
// with a floor of 1 so every included endpoint remains selectable.
func effectiveWeight(ep RouteEndpoint, tier TopologyTier, topo topologyConfig) int {
	base := ep.Weight
	if base <= 0 {
		base = DefaultEndpointWeight
	}
	tierCoeff := topo.crossRegion
	switch tier {
	case TierSameAZ:
		tierCoeff = topo.sameAZ
	case TierSameRegion:
		tierCoeff = topo.sameRegion
	}
	healthPct := 100
	switch {
	case ep.PanicRetained:
		healthPct = topo.retainedPct
	case ep.Health == HealthDegraded:
		healthPct = topo.degradedPct
	}
	weight := base * tierCoeff * healthPct / 10000
	if weight < 1 {
		weight = 1
	}
	return weight
}

// WeightedEntry is a route endpoint annotated with its topology tier and
// effective selection weight for a specific Locality.
type WeightedEntry struct {
	Route  RouteEndpoint
	Tier   TopologyTier
	Weight int
}

// WeightedRouteSet is the topology-aware weighted endpoint set for one
// Locality. Entries are sorted by tier then stable endpoint identity.
type WeightedRouteSet struct {
	Locality    Locality
	Entries     []WeightedEntry
	TotalWeight int
	topo        topologyConfig
}

// Select builds the weighted topology-aware set for loc from the table's
// routes. The hierarchy (same AZ -> same region -> cross region) is expressed
// by each entry's Tier and weight coefficient.
func (t *RouteTable) Select(loc Locality) *WeightedRouteSet {
	set := &WeightedRouteSet{Locality: loc, topo: t.topo}
	for _, route := range t.Routes {
		tier := TierFor(route.Endpoint, loc)
		weight := effectiveWeight(route, tier, t.topo)
		set.Entries = append(set.Entries, WeightedEntry{
			Route:  route,
			Tier:   tier,
			Weight: weight,
		})
		set.TotalWeight += weight
	}
	sort.SliceStable(set.Entries, func(i, j int) bool {
		a, b := set.Entries[i], set.Entries[j]
		if a.Tier != b.Tier {
			return a.Tier < b.Tier
		}
		return endpointID(a.Route.Cluster, a.Route.Key) < endpointID(b.Route.Cluster, b.Route.Key)
	})
	return set
}

// TierEntries returns the entries belonging to one topology tier, in the
// set's stable order.
func (s *WeightedRouteSet) TierEntries(tier TopologyTier) []WeightedEntry {
	var out []WeightedEntry
	for _, entry := range s.Entries {
		if entry.Tier == tier {
			out = append(out, entry)
		}
	}
	return out
}

// PreferredTier returns the closest non-empty topology tier and true. It is
// the tier the topology-aware router would drain first when degrading.
func (s *WeightedRouteSet) PreferredTier() (TopologyTier, bool) {
	for tier := TierSameAZ; tier <= TierCrossRegion; tier++ {
		if len(s.TierEntries(tier)) > 0 {
			return tier, true
		}
	}
	return TierCrossRegion, false
}

// Pick performs one deterministic weighted selection using seed. Repeated calls
// with the same seed return the same entry; use Picker for a seeded stream.
func (s *WeightedRouteSet) Pick(seed uint64) (WeightedEntry, bool) {
	if s.TotalWeight <= 0 || len(s.Entries) == 0 {
		return WeightedEntry{}, false
	}
	rng := newXorShift64(seed)
	target := rng.next() % uint64(s.TotalWeight)
	var cumulative uint64
	for _, entry := range s.Entries {
		cumulative += uint64(entry.Weight)
		if target < cumulative {
			return entry, true
		}
	}
	return s.Entries[len(s.Entries)-1], true
}

// WeightedPicker emits a deterministic stream of weighted picks.
type WeightedPicker struct {
	set *WeightedRouteSet
	rng *xorshift64
}

// Picker creates a WeightedPicker seeded with seed.
func (s *WeightedRouteSet) Picker(seed uint64) *WeightedPicker {
	return &WeightedPicker{set: s, rng: newXorShift64(seed)}
}

// Next returns the next weighted entry in the deterministic stream.
func (p *WeightedPicker) Next() (WeightedEntry, bool) {
	if p.set.TotalWeight <= 0 || len(p.set.Entries) == 0 {
		return WeightedEntry{}, false
	}
	target := p.rng.next() % uint64(p.set.TotalWeight)
	var cumulative uint64
	for _, entry := range p.set.Entries {
		cumulative += uint64(entry.Weight)
		if target < cumulative {
			return entry, true
		}
	}
	return p.set.Entries[len(p.set.Entries)-1], true
}

// xorshift64 is a small deterministic PRNG with no external dependency.
type xorshift64 struct {
	state uint64
}

func newXorShift64(seed uint64) *xorshift64 {
	if seed == 0 {
		seed = 0x9E3779B97F4A7C15
	}
	return &xorshift64{state: seed}
}

func (x *xorshift64) next() uint64 {
	state := x.state
	state ^= state << 13
	state ^= state >> 7
	state ^= state << 17
	x.state = state
	return state
}
