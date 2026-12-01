package rendezvous

import (
	"context"
	"fmt"
	"sort"
	"strings"
)

// PartitionRanges splits the half-open logical byte range [0,total) into n
// contiguous, balanced partitions. The first total%n partitions are one byte
// longer. The layout is the canonical deterministic sharding used by both
// checkpoint writers and the reshard planner.
func PartitionRanges(total int64, n int) []UnitRange {
	if n <= 0 {
		return nil
	}
	ranges := make([]UnitRange, n)
	base := total / int64(n)
	remainder := total % int64(n)
	var start int64
	for i := 0; i < n; i++ {
		size := base
		if int64(i) < remainder {
			size++
		}
		ranges[i] = UnitRange{Start: start, End: start + size}
		start += size
	}
	return ranges
}

// SourceSlice is a byte slice taken from one old rank shard. LocalStart and
// LocalEnd are offsets inside the old shard payload; GlobalStart/GlobalEnd are
// the corresponding offsets in the logical parameter buffer.
type SourceSlice struct {
	OldRank     int
	LocalStart  int64
	LocalEnd    int64
	GlobalStart int64
	GlobalEnd   int64
}

// ReshardEntry is the deterministic remapping for one new rank.
type ReshardEntry struct {
	NewRank     int
	GlobalStart int64
	GlobalEnd   int64
	Sources     []SourceSlice
}

// ReshardPlan is the deterministic parameter shard remapping from a valid
// checkpoint at OldWorldSize to a restarted view at NewWorldSize.
type ReshardPlan struct {
	PlanID       string
	FromStep     int64
	OldWorldSize int
	NewWorldSize int
	TotalBytes   int64
	OldLayout    []UnitRange
	NewLayout    []UnitRange
	Entries      []ReshardEntry
}

// ReshardedShard is one reassembled new-rank shard.
type ReshardedShard struct {
	Rank     int
	Data     []byte
	Checksum string
}

// BuildReshardPlan derives the deterministic remapping plan for a completed,
// verified checkpoint step and a new world size. It refuses incomplete
// checkpoints and invalid sizes. The same inputs always produce a plan with
// the same PlanID and identical entries.
func BuildReshardPlan(meta *CheckpointStep, newWorldSize int) (*ReshardPlan, error) {
	if meta == nil {
		return nil, fmt.Errorf("%w: nil checkpoint metadata", ErrCheckpointNotValid)
	}
	if newWorldSize < 1 {
		return nil, fmt.Errorf("%w: newWorldSize must be >= 1, got %d", ErrReshardBounds, newWorldSize)
	}
	if !meta.Complete {
		return nil, fmt.Errorf("%w: step %d has %d/%d shards", ErrCheckpointNotValid, meta.Step, len(meta.Shards), meta.WorldSize)
	}
	if meta.WorldSize < 1 || meta.TotalBytes < 0 {
		return nil, fmt.Errorf("%w: checkpoint step %d has invalid layout", ErrReshardBounds, meta.Step)
	}

	oldLayout := PartitionRanges(meta.TotalBytes, meta.WorldSize)
	newLayout := PartitionRanges(meta.TotalBytes, newWorldSize)
	entries := make([]ReshardEntry, 0, newWorldSize)
	for newRank, newRange := range newLayout {
		entry := ReshardEntry{
			NewRank:     newRank,
			GlobalStart: newRange.Start,
			GlobalEnd:   newRange.End,
		}
		for oldRank, oldRange := range oldLayout {
			overlapStart := maxInt64(newRange.Start, oldRange.Start)
			overlapEnd := minInt64(newRange.End, oldRange.End)
			if overlapStart >= overlapEnd {
				continue
			}
			entry.Sources = append(entry.Sources, SourceSlice{
				OldRank:     oldRank,
				LocalStart:  overlapStart - oldRange.Start,
				LocalEnd:    overlapEnd - oldRange.Start,
				GlobalStart: overlapStart,
				GlobalEnd:   overlapEnd,
			})
		}
		entries = append(entries, entry)
	}

	plan := &ReshardPlan{
		FromStep:     meta.Step,
		OldWorldSize: meta.WorldSize,
		NewWorldSize: newWorldSize,
		TotalBytes:   meta.TotalBytes,
		OldLayout:    oldLayout,
		NewLayout:    newLayout,
		Entries:      entries,
	}
	plan.PlanID = ComputePlanID(plan)
	return plan, nil
}

// ComputePlanID returns the stable content identifier of a plan.
func ComputePlanID(plan *ReshardPlan) string {
	var b strings.Builder
	fmt.Fprintf(&b, "step=%d old=%d new=%d total=%d\n", plan.FromStep, plan.OldWorldSize, plan.NewWorldSize, plan.TotalBytes)
	for _, entry := range plan.Entries {
		fmt.Fprintf(&b, "entry=%d range=[%d,%d)", entry.NewRank, entry.GlobalStart, entry.GlobalEnd)
		for _, src := range entry.Sources {
			fmt.Fprintf(&b, " src(old=%d,local=[%d,%d),global=[%d,%d))", src.OldRank, src.LocalStart, src.LocalEnd, src.GlobalStart, src.GlobalEnd)
		}
		b.WriteByte('\n')
	}
	return "rs-" + ChecksumSHA256([]byte(b.String()))[:16]
}

// ExecuteReshard verifies every source shard checksum against the checkpoint
// acknowledgements, slices the required byte ranges and concatenates them in
// plan order to produce one shard per new rank. On any verification or bounds
// failure it returns an error and no shards; dirty checkpoints never produce
// loadable output.
func ExecuteReshard(ctx context.Context, plan *ReshardPlan, meta *CheckpointStep, store ShardStore) ([]ReshardedShard, error) {
	if plan == nil || meta == nil || store == nil {
		return nil, fmt.Errorf("rendezvous: reshard requires plan, checkpoint metadata and store")
	}
	if !meta.Complete || meta.Step != plan.FromStep || meta.WorldSize != plan.OldWorldSize {
		return nil, fmt.Errorf("%w: plan does not match a valid checkpoint metadata", ErrCheckpointNotValid)
	}

	// Read and verify each old shard at most once.
	oldData := make(map[int][]byte, plan.OldWorldSize)
	for oldRank := 0; oldRank < plan.OldWorldSize; oldRank++ {
		rec := meta.Shards[oldRank]
		if rec == nil {
			return nil, fmt.Errorf("%w: step=%d rank=%d", ErrShardMissing, plan.FromStep, oldRank)
		}
		data, storedChecksum, err := store.ReadShard(ctx, plan.FromStep, oldRank)
		if err != nil {
			return nil, err
		}
		computed := ChecksumSHA256(data)
		if computed != rec.Ack.Checksum {
			return nil, fmt.Errorf("%w: source step=%d oldRank=%d (ack=%s computed=%s)", ErrChecksumMismatch, plan.FromStep, oldRank, rec.Ack.Checksum, computed)
		}
		if storedChecksum != "" && storedChecksum != rec.Ack.Checksum {
			return nil, fmt.Errorf("%w: store checksum divergence step=%d oldRank=%d", ErrChecksumMismatch, plan.FromStep, oldRank)
		}
		if int64(len(data)) != plan.OldLayout[oldRank].Len() {
			return nil, fmt.Errorf("%w: old shard %d length %d != layout %d", ErrChecksumMismatch, oldRank, len(data), plan.OldLayout[oldRank].Len())
		}
		oldData[oldRank] = data
	}

	shards := make([]ReshardedShard, 0, len(plan.Entries))
	for _, entry := range plan.Entries {
		payload := make([]byte, 0, entry.GlobalEnd-entry.GlobalStart)
		for _, src := range entry.Sources {
			data := oldData[src.OldRank]
			if src.LocalStart < 0 || src.LocalEnd > int64(len(data)) || src.LocalStart > src.LocalEnd {
				return nil, fmt.Errorf("%w: plan slice out of bounds for oldRank=%d", ErrReshardBounds, src.OldRank)
			}
			payload = append(payload, data[src.LocalStart:src.LocalEnd]...)
		}
		if int64(len(payload)) != entry.GlobalEnd-entry.GlobalStart {
			return nil, fmt.Errorf("%w: new rank %d payload length %d != range %d", ErrReshardBounds, entry.NewRank, len(payload), entry.GlobalEnd-entry.GlobalStart)
		}
		shards = append(shards, ReshardedShard{
			Rank:     entry.NewRank,
			Data:     payload,
			Checksum: ChecksumSHA256(payload),
		})
	}

	// Entries are generated in new-rank order; sort defensively for output.
	sort.Slice(shards, func(i, j int) bool { return shards[i].Rank < shards[j].Rank })
	return shards, nil
}

func minInt64(a, b int64) int64 {
	if a < b {
		return a
	}
	return b
}

func maxInt64(a, b int64) int64 {
	if a > b {
		return a
	}
	return b
}
