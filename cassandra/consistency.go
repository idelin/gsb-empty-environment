package cassandra

import (
	"errors"
	"fmt"
	"sort"
)

// ConsistencyLevel enumerates the supported tunable consistency levels.
type ConsistencyLevel int

const (
	// ONE requires a single successful replica.
	ONE ConsistencyLevel = iota + 1
	// QUORUM requires a majority across all replica-owning datacenters.
	QUORUM
	// LOCAL_QUORUM requires a majority inside LocalDC only.
	LOCAL_QUORUM
	// EACH_QUORUM requires a majority independently in every datacenter.
	EACH_QUORUM
	// ALL requires every replica in every datacenter.
	ALL
)

// String returns the Cassandra level name.
func (cl ConsistencyLevel) String() string {
	switch cl {
	case ONE:
		return "ONE"
	case QUORUM:
		return "QUORUM"
	case LOCAL_QUORUM:
		return "LOCAL_QUORUM"
	case EACH_QUORUM:
		return "EACH_QUORUM"
	case ALL:
		return "ALL"
	default:
		return fmt.Sprintf("ConsistencyLevel(%d)", int(cl))
	}
}

// ErrInvalidConsistency is returned for unknown consistency levels or a
// missing local datacenter for a local-only level.
var ErrInvalidConsistency = errors.New("cassandra: invalid consistency level")

// ConsistencyError reports an operation that could not collect the votes
// required by its consistency level.
type ConsistencyError struct {
	// Level is the requested consistency level.
	Level ConsistencyLevel
	// Operation is "read", "write" or "read repair".
	Operation string
	// Required is the minimum total number of acknowledgements required.
	Required int
	// Achieved is the total number of acknowledgements actually received.
	Achieved int
	// PerDCRequired maps each datacenter to its local requirement.
	PerDCRequired map[string]int
	// PerDCAchieved maps each datacenter to the votes it contributed.
	PerDCAchieved map[string]int
}

func (e *ConsistencyError) Error() string {
	dcs := make([]string, 0, len(e.PerDCRequired))
	for dc := range e.PerDCRequired {
		dcs = append(dcs, dc)
	}
	sort.Strings(dcs)
	detail := ""
	for _, dc := range dcs {
		if detail != "" {
			detail += ", "
		}
		detail += fmt.Sprintf("%s=%d/%d", dc, e.PerDCAchieved[dc], e.PerDCRequired[dc])
	}
	return fmt.Sprintf("cassandra: %s at %s failed: total %d/%d [%s]",
		e.Operation, e.Level, e.Achieved, e.Required, detail)
}

// Is marks every ConsistencyError as satisfying errors.Is(err, ErrUnavailable).
func (*ConsistencyError) Is(target error) bool {
	return target == ErrUnavailable
}

// ErrUnavailable is the sentinel wrapped by every ConsistencyError.
var ErrUnavailable = errors.New("cassandra: insufficient replicas for consistency level")

// AckRequirement is the resolved vote matrix for one operation.
type AckRequirement struct {
	level         ConsistencyLevel
	totalRequired int
	perDC         map[string]int
	localDC       string
}

// BlockFor resolves the acknowledgement requirement of cl for replicas
// placed with replication factor rf. localDC is only consulted for
// LOCAL_QUORUM.
func BlockFor(cl ConsistencyLevel, rf map[string]int, localDC string) (AckRequirement, error) {
	req := AckRequirement{level: cl, perDC: make(map[string]int), localDC: localDC}
	dcs := make([]string, 0, len(rf))
	totalRF := 0
	for dc, factor := range rf {
		if factor < 0 {
			return AckRequirement{}, fmt.Errorf("%w: negative rf for dc %q", ErrInvalidConsistency, dc)
		}
		if factor == 0 {
			continue
		}
		dcs = append(dcs, dc)
		totalRF += factor
		req.perDC[dc] = 0
	}
	sort.Strings(dcs)
	switch cl {
	case ONE:
		req.perDC = map[string]int{}
		req.totalRequired = 1
	case QUORUM:
		req.perDC = map[string]int{}
		req.totalRequired = totalRF/2 + 1
	case LOCAL_QUORUM:
		factor, ok := rf[localDC]
		if !ok || factor <= 0 {
			return AckRequirement{}, fmt.Errorf("%w: LOCAL_QUORUM needs local dc %q with replicas",
				ErrInvalidConsistency, localDC)
		}
		req.perDC = map[string]int{localDC: factor/2 + 1}
		req.totalRequired = factor/2 + 1
	case EACH_QUORUM:
		for _, dc := range dcs {
			need := rf[dc]/2 + 1
			req.perDC[dc] = need
			req.totalRequired += need
		}
	case ALL:
		for _, dc := range dcs {
			req.perDC[dc] = rf[dc]
			req.totalRequired += rf[dc]
		}
	default:
		return AckRequirement{}, fmt.Errorf("%w: %d", ErrInvalidConsistency, cl)
	}
	return req, nil
}

// Level returns the consistency level the requirement was resolved for.
func (r AckRequirement) Level() ConsistencyLevel { return r.level }

// TotalRequired returns the minimum total acknowledgement count.
func (r AckRequirement) TotalRequired() int { return r.totalRequired }

// PerDCRequired returns a copy of the per-datacenter acknowledgement matrix.
func (r AckRequirement) PerDCRequired() map[string]int {
	out := make(map[string]int, len(r.perDC))
	for dc, need := range r.perDC {
		out[dc] = need
	}
	return out
}

// Satisfied reports whether the successful replica addresses meet the
// requirement. Votes from datacenters without a local requirement (for
// example remote votes under LOCAL_QUORUM) never substitute for missing
// local votes, and EACH_QUORUM votes from another DC cannot cover a short DC.
func (r AckRequirement) Satisfied(topology *Topology, acks []string) bool {
	perDCAchieved, total := r.count(topology, acks)
	if total < r.totalRequired {
		return false
	}
	for dc, need := range r.perDC {
		if perDCAchieved[dc] < need {
			return false
		}
	}
	return true
}

// count tallies acknowledgements per datacenter, ignoring duplicate addresses
// and unknown nodes.
func (r AckRequirement) count(topology *Topology, acks []string) (map[string]int, int) {
	seen := make(map[string]struct{}, len(acks))
	perDC := make(map[string]int, len(r.perDC))
	total := 0
	for _, address := range acks {
		if _, dup := seen[address]; dup {
			continue
		}
		node, ok := topology.Lookup(address)
		if !ok {
			continue
		}
		seen[address] = struct{}{}
		total++
		perDC[node.DC]++
	}
	return perDC, total
}

// Check converts an unsatisfied vote set into a ConsistencyError and returns
// nil when the requirement is met. The operation label ("read", "write" or
// "read repair") is embedded in the error.
func (r AckRequirement) Check(topology *Topology, operation string, acks []string) error {
	perDCAchieved, total := r.count(topology, acks)
	for dc := range r.perDC {
		if _, ok := perDCAchieved[dc]; !ok {
			perDCAchieved[dc] = 0
		}
	}
	if total >= r.totalRequired {
		allDC := true
		for dc, need := range r.perDC {
			if perDCAchieved[dc] < need {
				allDC = false
				break
			}
		}
		if allDC {
			return nil
		}
	}
	return &ConsistencyError{
		Level:         r.level,
		Operation:     operation,
		Required:      r.totalRequired,
		Achieved:      total,
		PerDCRequired: r.PerDCRequired(),
		PerDCAchieved: perDCAchieved,
	}
}

// ContactCount returns the number of replicas a read at this level must
// contact. For per-datacenter levels the requirement is distributed across
// datacenters, so EACH_QUORUM contacts a quorum in every DC rather than a
// global quorum. The result is capped by the number of available replicas.
func (r AckRequirement) ContactCount(topology *Topology, replicas []string) int {
	if len(r.perDC) == 0 {
		if r.totalRequired >= len(replicas) {
			return len(replicas)
		}
		return r.totalRequired
	}

	perDCAvailable := make(map[string]int)
	for _, address := range replicas {
		if node, ok := topology.Lookup(address); ok {
			perDCAvailable[node.DC]++
		}
	}
	// Global levels (ONE, QUORUM, ALL) have no per-DC requirement map, so
	// distribute the block count across datacenters proportionally instead
	// of exhausting the first DC on the replica list.
	total := 0
	if len(r.perDC) == 0 {
		dcs := topology.Datacenters()
		remaining := r.totalRequired
		for _, dc := range dcs {
			available := perDCAvailable[dc]
			take := available
			if take > remaining {
				take = remaining
			}
			total += take
			remaining -= take
		}
		if total > len(replicas) {
			return len(replicas)
		}
		return total
	}
	for dc, need := range r.perDC {
		available := perDCAvailable[dc]
		if need >= available {
			total += available
		} else {
			total += need
		}
	}
	if total > len(replicas) {
		return len(replicas)
	}
	return total
}
