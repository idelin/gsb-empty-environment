package snapshotter

import (
	"fmt"
	"sort"
	"strings"
	"time"
)

// GCResult reports the outcome of one reachability and reclamation pass.
type GCResult struct {
	Removed        []string    `json:"removed"`
	RemovedIDs     []string    `json:"removedIds"`
	Retained       []string    `json:"retained"`
	ReclaimedBytes int64       `json:"reclaimedBytes"`
	ExpiredLeases  []string    `json:"expiredLeases,omitempty"`
	UnresolvedRefs []string    `json:"unresolvedRefs,omitempty"`
	Warnings       []string    `json:"warnings,omitempty"`
	Usage          UsageReport `json:"usage"`
}

// GC expires due leases, computes reachability, and removes every snapshot
// that is not protected by an active lease, an explicit gc.ref label, or as
// an ancestor of such a snapshot.
//
// Removal is reported in reverse topological order: children are removed
// before their parents.
func (s *Snapshotter) GC(now ...time.Time) (*GCResult, error) {
	if len(now) > 1 {
		return nil, invalidArgument("GC accepts at most one time value")
	}
	at := pickNow(s.clock, now)

	s.mu.Lock()
	defer s.mu.Unlock()

	result := &GCResult{}
	result.ExpiredLeases = s.expireLeasesLocked(at)

	activeLeases := make(map[string]bool, len(s.leases))
	for id, lease := range s.leases {
		if lease.ActiveAt(at) {
			activeLeases[id] = true
		}
	}

	roots := make(map[string]bool)
	for _, record := range s.byID {
		if record.LeaseID != "" && activeLeases[record.LeaseID] {
			roots[record.ID] = true
		}
	}

	resolveRefs := func(labels map[string]string) {
		for name, value := range labels {
			if name != LabelGCRef && !strings.HasPrefix(name, LabelGCRef+".") {
				continue
			}
			for _, ref := range splitGCRefs(value) {
				target := s.aliases[ref]
				if target == nil {
					result.UnresolvedRefs = append(result.UnresolvedRefs, ref)
					continue
				}
				roots[target.ID] = true
			}
		}
	}

	for id := range s.leases {
		if activeLeases[id] {
			resolveRefs(s.leases[id].Labels)
		}
	}
	for _, record := range s.byID {
		resolveRefs(record.Labels)
	}

	protected := make(map[string]bool, len(roots))
	queue := make([]string, 0, len(roots))
	for id := range roots {
		queue = append(queue, id)
	}
	for len(queue) > 0 {
		id := queue[len(queue)-1]
		queue = queue[:len(queue)-1]
		if protected[id] {
			continue
		}
		record := s.byID[id]
		if record == nil {
			continue
		}
		protected[id] = true
		if record.parentID != "" {
			queue = append(queue, record.parentID)
		}
	}

	unreachable := make(map[string]bool)
	for id := range s.byID {
		if !protected[id] {
			unreachable[id] = true
		}
	}

	type removalCandidate struct {
		record *snapshotRecord
		depth  int
	}
	candidates := make([]removalCandidate, 0, len(unreachable))
	for id := range unreachable {
		candidates = append(candidates, removalCandidate{
			record: s.byID[id],
			depth:  s.depthLocked(id),
		})
	}
	sort.Slice(candidates, func(i, j int) bool {
		if candidates[i].depth != candidates[j].depth {
			return candidates[i].depth > candidates[j].depth
		}
		return candidates[i].record.seq < candidates[j].record.seq
	})

	for _, candidate := range candidates {
		record := candidate.record
		size, err := s.layerSizeLocked(record.ID)
		if err != nil {
			result.Warnings = append(result.Warnings,
				fmt.Sprintf("measure %s: %v", record.Identifier(), err))
		} else {
			result.ReclaimedBytes += size
		}
		if err := s.removeLayerDirs(record); err != nil {
			result.Warnings = append(result.Warnings,
				fmt.Sprintf("remove %s: %v", record.Identifier(), err))
		}
		result.Removed = append(result.Removed, record.Identifier())
		result.RemovedIDs = append(result.RemovedIDs, record.ID)
		s.deleteRecordLocked(record)
	}

	for _, id := range sortedSnapshotIDs(s.byID) {
		result.Retained = append(result.Retained, s.byID[id].Identifier())
	}
	sort.Strings(result.UnresolvedRefs)

	usage, err := s.buildUsageLocked()
	if err != nil {
		return result, err
	}
	result.Usage = usage
	return result, nil
}

// CollectGarbage is an alias for GC.
func (s *Snapshotter) CollectGarbage(now ...time.Time) (*GCResult, error) {
	return s.GC(now...)
}

// RunGC is an alias for GC.
func (s *Snapshotter) RunGC(now ...time.Time) (*GCResult, error) {
	return s.GC(now...)
}

func (s *Snapshotter) depthLocked(id string) int {
	depth := 0
	current := s.byID[id]
	for current != nil && current.parentID != "" {
		depth++
		if depth > len(s.byID) {
			break
		}
		current = s.byID[current.parentID]
	}
	return depth
}
