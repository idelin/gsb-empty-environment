package scheduler

import (
	"sort"
	"sync"
)

// MapOutputTracker stores exactly one valid shuffle output location per
// (stage, partition). It is safe for concurrent readers and writers.
//
// Commit is first-writer-wins. Invalidate removes an entry; a later Commit for
// the same partition succeeds again, which is how a recomputed map partition
// replaces its lost output.
type MapOutputTracker struct {
	mu      sync.RWMutex
	outputs map[StageID]map[PartitionID]MapOutput
}

// NewMapOutputTracker returns an empty tracker.
func NewMapOutputTracker() *MapOutputTracker {
	return &MapOutputTracker{outputs: make(map[StageID]map[PartitionID]MapOutput)}
}

// Commit inserts out if no valid location exists for its partition. It reports
// whether the entry was inserted.
func (t *MapOutputTracker) Commit(out MapOutput) bool {
	t.mu.Lock()
	defer t.mu.Unlock()

	parts := t.outputs[out.Stage]
	if parts == nil {
		parts = make(map[PartitionID]MapOutput)
		t.outputs[out.Stage] = parts
	}
	if _, exists := parts[out.Partition]; exists {
		return false
	}
	parts[out.Partition] = out
	return true
}

// Invalidate removes one partition and returns the removed location.
func (t *MapOutputTracker) Invalidate(stage StageID, partition PartitionID) (MapOutput, bool) {
	t.mu.Lock()
	defer t.mu.Unlock()

	parts := t.outputs[stage]
	out, ok := parts[partition]
	if !ok {
		return MapOutput{}, false
	}
	delete(parts, partition)
	if len(parts) == 0 {
		delete(t.outputs, stage)
	}
	return out, true
}

// InvalidateAll removes every valid output of a stage and returns the removed
// locations in partition order.
func (t *MapOutputTracker) InvalidateAll(stage StageID) []MapOutput {
	t.mu.Lock()
	defer t.mu.Unlock()

	parts := t.outputs[stage]
	if len(parts) == 0 {
		return nil
	}
	out := make([]MapOutput, 0, len(parts))
	for _, loc := range parts {
		out = append(out, loc)
	}
	delete(t.outputs, stage)
	sort.Slice(out, func(i, j int) bool { return out[i].Partition < out[j].Partition })
	return out
}

// Lookup returns the valid output for a partition.
func (t *MapOutputTracker) Lookup(stage StageID, partition PartitionID) (MapOutput, bool) {
	t.mu.RLock()
	defer t.mu.RUnlock()

	out, ok := t.outputs[stage][partition]
	return out, ok
}

// Valid reports whether a partition has a committed location.
func (t *MapOutputTracker) Valid(stage StageID, partition PartitionID) bool {
	t.mu.RLock()
	defer t.mu.RUnlock()
	_, ok := t.outputs[stage][partition]
	return ok
}

// Count returns the number of valid outputs for a stage.
func (t *MapOutputTracker) Count(stage StageID) int {
	t.mu.RLock()
	defer t.mu.RUnlock()
	return len(t.outputs[stage])
}

// Missing returns the subset of wanted that has no valid output.
func (t *MapOutputTracker) Missing(stage StageID, wanted []PartitionID) []PartitionID {
	t.mu.RLock()
	defer t.mu.RUnlock()

	var missing []PartitionID
	for _, p := range wanted {
		if _, ok := t.outputs[stage][p]; !ok {
			missing = append(missing, p)
		}
	}
	sort.Slice(missing, func(i, j int) bool { return missing[i] < missing[j] })
	return missing
}

// ValidPartitions returns all valid partitions of a stage in ascending order.
func (t *MapOutputTracker) ValidPartitions(stage StageID) []PartitionID {
	t.mu.RLock()
	defer t.mu.RUnlock()

	parts := t.outputs[stage]
	out := make([]PartitionID, 0, len(parts))
	for p := range parts {
		out = append(out, p)
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// OutputsOnExecutor returns the partitions of a stage whose current valid
// output lives on executor, in ascending order.
func (t *MapOutputTracker) OutputsOnExecutor(stage StageID, executor string) []PartitionID {
	t.mu.RLock()
	defer t.mu.RUnlock()

	var out []PartitionID
	for p, loc := range t.outputs[stage] {
		if loc.Executor == executor {
			out = append(out, p)
		}
	}
	sort.Slice(out, func(i, j int) bool { return out[i] < out[j] })
	return out
}

// Snapshot returns a copy of all valid locations of a stage.
func (t *MapOutputTracker) Snapshot(stage StageID) map[PartitionID]MapOutput {
	t.mu.RLock()
	defer t.mu.RUnlock()

	parts := t.outputs[stage]
	out := make(map[PartitionID]MapOutput, len(parts))
	for p, loc := range parts {
		out[p] = loc
	}
	return out
}
