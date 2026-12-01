package rendezvous_test

import (
	"bytes"
	"context"
	"errors"
	"fmt"
	"reflect"
	"testing"

	"prescreen.local/ps-61053c8ea1/rendezvous"
)

func buildValidCheckpoint(t *testing.T, ctx context.Context, store rendezvous.ShardStore, step int64, oldWorldSize int, totalBytes int64) *rendezvous.CheckpointStep {
	t.Helper()
	cm := rendezvous.NewCheckpointManager(store, nil)
	persistStep(t, ctx, cm, step, oldWorldSize, totalBytes)
	meta, ok := cm.LatestValidMeta()
	if !ok {
		t.Fatal("checkpoint did not become valid")
	}
	return meta
}

func assertReconstructedGlobal(t *testing.T, meta *rendezvous.CheckpointStep, shards []rendezvous.ReshardedShard) {
	t.Helper()
	var rebuilt bytes.Buffer
	for _, shard := range shards {
		if shard.Rank < 0 || shard.Rank >= len(shards) {
			t.Fatalf("bad reshard rank %d", shard.Rank)
		}
		if shard.Checksum != rendezvous.ChecksumSHA256(shard.Data) {
			t.Fatalf("resharded shard %d checksum invalid", shard.Rank)
		}
		rebuilt.Write(shard.Data)
	}
	expected := make([]byte, meta.TotalBytes)
	fillDeterministicPattern(expected, meta.Step, 0)
	if !bytes.Equal(rebuilt.Bytes(), expected) {
		t.Fatalf("reshard reconstruction mismatch: rebuilt %d bytes, expected %d", rebuilt.Len(), len(expected))
	}
}

func TestReshardPlanDeterministicAndReconstructsAcrossSizes(t *testing.T) {
	ctx := context.Background()
	cases := []struct {
		oldN int
		newN int
	}{
		{4, 3}, // scale in across boundary spans
		{4, 6}, // scale out
		{2, 5},
		{8, 2}, // big scale-in, each new rank spans multiple old shards
		{1, 4},
		{5, 5}, // unchanged topology
		{3, 7},
	}
	for _, tc := range cases {
		t.Run(fmt.Sprintf("%d-to-%d", tc.oldN, tc.newN), func(t *testing.T) {
			const total int64 = 4096 + 37
			store := rendezvous.NewMemoryShardStore()
			meta := buildValidCheckpoint(t, ctx, store, 11, tc.oldN, total)

			plan1, err := rendezvous.BuildReshardPlan(meta, tc.newN)
			if err != nil {
				t.Fatalf("BuildReshardPlan %d->%d: %v", tc.oldN, tc.newN, err)
			}
			plan2, err := rendezvous.BuildReshardPlan(meta, tc.newN)
			if err != nil {
				t.Fatal(err)
			}
			if plan1.PlanID != plan2.PlanID || !reflect.DeepEqual(plan1, plan2) {
				t.Fatal("reshard plan is not deterministic across builds")
			}
			if plan1.PlanID[:3] != "rs-" {
				t.Fatalf("unexpected plan id %q", plan1.PlanID)
			}
			if plan1.OldWorldSize != tc.oldN || plan1.NewWorldSize != tc.newN || plan1.TotalBytes != total {
				t.Fatalf("plan header mismatch: %+v", plan1)
			}
			if len(plan1.Entries) != tc.newN {
				t.Fatalf("entries = %d, want %d", len(plan1.Entries), tc.newN)
			}

			// New-rank ranges must be contiguous and cover the whole buffer.
			var covered int64
			for rank, entry := range plan1.Entries {
				if entry.NewRank != rank {
					t.Fatalf("entries not ordered by new rank at %d", rank)
				}
				if entry.GlobalStart != covered {
					t.Fatalf("rank %d starts at %d, expected %d (gap/overlap)", rank, entry.GlobalStart, covered)
				}
				if entry.GlobalEnd <= entry.GlobalStart {
					t.Fatalf("rank %d has empty range", rank)
				}
				covered = entry.GlobalEnd
				lastOldRank := -1
				var sliceLen int64
				for _, src := range entry.Sources {
					if src.OldRank <= lastOldRank {
						t.Fatalf("sources for rank %d not ordered by old rank", rank)
					}
					lastOldRank = src.OldRank
					if src.LocalEnd <= src.LocalStart {
						t.Fatalf("bad source slice %+v", src)
					}
					sliceLen += src.LocalEnd - src.LocalStart
				}
				if sliceLen != entry.GlobalEnd-entry.GlobalStart {
					t.Fatalf("source slices total %d != entry range %d", sliceLen, entry.GlobalEnd-entry.GlobalStart)
				}
			}
			if covered != total {
				t.Fatalf("coverage ends at %d, want %d", covered, total)
			}

			shards, err := rendezvous.ExecuteReshard(ctx, plan1, meta, store)
			if err != nil {
				t.Fatalf("ExecuteReshard %d->%d: %v", tc.oldN, tc.newN, err)
			}
			if len(shards) != tc.newN {
				t.Fatalf("resharded shards = %d, want %d", len(shards), tc.newN)
			}
			assertReconstructedGlobal(t, meta, shards)
		})
	}
}

func TestReshardPlanRefusesIncompleteCheckpoint(t *testing.T) {
	ctx := context.Background()
	cm := rendezvous.NewCheckpointManager(rendezvous.NewMemoryShardStore(), nil)
	if err := cm.BeginStep(1, 3, 256); err != nil {
		t.Fatal(err)
	}
	layout := rendezvous.PartitionRanges(256, 3)
	for rank := 0; rank < 2; rank++ {
		data := make([]byte, layout[rank].Len())
		fillDeterministicPattern(data, 1, layout[rank].Start)
		if _, _, err := cm.PersistShard(ctx, 1, rank, data, "w"); err != nil {
			t.Fatal(err)
		}
	}
	partial, _ := cm.GetStep(1)
	if _, err := rendezvous.BuildReshardPlan(partial, 4); !errors.Is(err, rendezvous.ErrCheckpointNotValid) {
		t.Fatalf("expected ErrCheckpointNotValid, got %v", err)
	}
	if _, err := rendezvous.BuildReshardPlan(nil, 4); !errors.Is(err, rendezvous.ErrCheckpointNotValid) {
		t.Fatalf("nil meta error = %v", err)
	}
	if _, err := rendezvous.BuildReshardPlan(partial, 0); !errors.Is(err, rendezvous.ErrReshardBounds) {
		t.Fatalf("bad new size error = %v", err)
	}
}

func TestReshardExecutionVerifiesChecksumsBeforeSlicing(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	meta := buildValidCheckpoint(t, ctx, store, 3, 4, 512)
	plan, err := rendezvous.BuildReshardPlan(meta, 2)
	if err != nil {
		t.Fatal(err)
	}
	store.CorruptShard(3, 2)
	shards, err := rendezvous.ExecuteReshard(ctx, plan, meta, store)
	if !errors.Is(err, rendezvous.ErrChecksumMismatch) {
		t.Fatalf("ExecuteReshard after corruption error = %v, want ErrChecksumMismatch", err)
	}
	if shards != nil {
		t.Fatal("ExecuteReshard returned partial shards after verification failure")
	}
}

func TestLoadLatestReshardedEndToEnd(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)
	persistStep(t, ctx, cm, 42, 6, 8192)

	plan, shards, err := cm.LoadLatestResharded(ctx, 4)
	if err != nil {
		t.Fatalf("LoadLatestResharded: %v", err)
	}
	if plan.FromStep != 42 || plan.OldWorldSize != 6 || plan.NewWorldSize != 4 {
		t.Fatalf("unexpected plan header: %+v", plan)
	}
	meta, _ := cm.LatestValidMeta()
	assertReconstructedGlobal(t, meta, shards)
}
