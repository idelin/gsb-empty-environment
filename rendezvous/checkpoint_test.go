package rendezvous_test

import (
	"context"
	"errors"
	"os"
	"path/filepath"
	"testing"

	"prescreen.local/ps-61053c8ea1/rendezvous"
)

func persistStep(t *testing.T, ctx context.Context, cm *rendezvous.CheckpointManager, step int64, worldSize int, totalBytes int64) {
	t.Helper()
	if err := cm.BeginStep(step, worldSize, totalBytes); err != nil {
		t.Fatalf("BeginStep(%d): %v", step, err)
	}
	layout := rendezvous.PartitionRanges(totalBytes, worldSize)
	for rank := 0; rank < worldSize; rank++ {
		rng := layout[rank]
		data := make([]byte, rng.Len())
		fillDeterministicPattern(data, step, rng.Start)
		if _, _, err := cm.PersistShard(ctx, step, rank, data, "worker"); err != nil {
			t.Fatalf("PersistShard(step=%d rank=%d): %v", step, rank, err)
		}
	}
}

func TestCompleteShardSetAdvancesLatestValidAtomically(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)

	if err := cm.BeginStep(1, 3, 300); err != nil {
		t.Fatalf("BeginStep: %v", err)
	}
	layout := rendezvous.PartitionRanges(300, 3)
	for rank := 0; rank < 3; rank++ {
		rng := layout[rank]
		data := make([]byte, rng.Len())
		fillDeterministicPattern(data, 1, rng.Start)
		ack, advanced, err := cm.PersistShard(ctx, 1, rank, data, "worker")
		if err != nil {
			t.Fatalf("PersistShard rank %d: %v", rank, err)
		}
		if ack.Checksum != rendezvous.ChecksumSHA256(data) {
			t.Fatalf("ack checksum mismatch")
		}
		if rank < 2 && advanced {
			t.Fatalf("latest advanced after only %d shards", rank+1)
		}
		if rank == 2 && !advanced {
			t.Fatal("latest did not advance when the final verified shard arrived")
		}
	}
	if cm.LatestValidStep() != 1 {
		t.Fatalf("LatestValidStep = %d, want 1", cm.LatestValidStep())
	}
	meta, ok := cm.LatestValidMeta()
	if !ok || !meta.Complete || len(meta.Shards) != 3 {
		t.Fatalf("latest meta not complete: ok=%v meta=%+v", ok, meta)
	}
	if err := cm.VerifyStep(ctx, 1); err != nil {
		t.Fatalf("VerifyStep: %v", err)
	}
}

func TestPartialShardSetNeverAdvancesAndCannotBePlanned(t *testing.T) {
	ctx := context.Background()
	cm := rendezvous.NewCheckpointManager(rendezvous.NewMemoryShardStore(), nil)

	persistStep(t, ctx, cm, 1, 2, 100)
	if cm.LatestValidStep() != 1 {
		t.Fatalf("baseline latest = %d, want 1", cm.LatestValidStep())
	}

	if err := cm.BeginStep(2, 3, 300); err != nil {
		t.Fatalf("BeginStep 2: %v", err)
	}
	layout := rendezvous.PartitionRanges(300, 3)
	for rank := 0; rank < 2; rank++ {
		rng := layout[rank]
		data := make([]byte, rng.Len())
		fillDeterministicPattern(data, 2, rng.Start)
		if _, _, err := cm.PersistShard(ctx, 2, rank, data, "worker"); err != nil {
			t.Fatalf("PersistShard partial rank %d: %v", rank, err)
		}
	}

	if cm.LatestValidStep() != 1 {
		t.Fatalf("latest advanced to %d despite missing shard", cm.LatestValidStep())
	}
	partial, ok := cm.GetStep(2)
	if !ok || partial.Complete || len(partial.Shards) != 2 {
		t.Fatalf("partial step state wrong: ok=%v complete=%v shards=%d", ok, partial.Complete, len(partial.Shards))
	}
	if steps := cm.ValidSteps(); len(steps) != 1 || steps[0] != 1 {
		t.Fatalf("ValidSteps = %v, want [1]", steps)
	}
	if _, err := rendezvous.BuildReshardPlan(partial, 4); !errors.Is(err, rendezvous.ErrCheckpointNotValid) {
		t.Fatalf("plan for partial step error = %v, want ErrCheckpointNotValid", err)
	}
	if _, err := cm.BuildLatestReshardPlan(4); err != nil {
		t.Fatalf("latest plan should still use valid step 1: %v", err)
	}
}

func TestChecksumMismatchAckIsRejected(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)
	if err := cm.BeginStep(1, 2, 64); err != nil {
		t.Fatal(err)
	}
	if _, _, err := cm.PersistShard(ctx, 1, 0, []byte("good-shard-zero"), "w0"); err != nil {
		t.Fatal(err)
	}
	if _, err := store.WriteShard(ctx, 1, 1, []byte("tampered-bytes")); err != nil {
		t.Fatal(err)
	}
	badAck := rendezvous.ShardAck{
		Step: 1, Rank: 1, NodeID: "w1",
		Checksum: rendezvous.ChecksumSHA256([]byte("original-good-shard-one")),
		Size:     24,
	}
	advanced, err := cm.AckShard(ctx, badAck)
	if !errors.Is(err, rendezvous.ErrChecksumMismatch) {
		t.Fatalf("AckShard error = %v, want ErrChecksumMismatch", err)
	}
	if advanced {
		t.Fatal("mismatched ack advanced checkpoint")
	}
	meta, _ := cm.GetStep(1)
	if meta.Complete {
		t.Fatal("step marked complete despite checksum failure")
	}
	if _, exists := meta.Shards[1]; exists {
		t.Fatal("failed ack was recorded as a valid shard")
	}
}

func TestCorruptLatestShardIsRefusedAtReshardLoad(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)
	persistStep(t, ctx, cm, 7, 2, 128)

	store.CorruptShard(7, 0)
	if err := cm.VerifyStep(ctx, 7); !errors.Is(err, rendezvous.ErrChecksumMismatch) {
		t.Fatalf("VerifyStep after corruption = %v, want ErrChecksumMismatch", err)
	}
	if _, _, err := cm.LoadLatestResharded(ctx, 3); !errors.Is(err, rendezvous.ErrChecksumMismatch) {
		t.Fatalf("LoadLatestResharded after corruption = %v, want ErrChecksumMismatch", err)
	}
}

func TestOutOfOrderCompletionAdvancesToGreatestValidStep(t *testing.T) {
	ctx := context.Background()
	cm := rendezvous.NewCheckpointManager(rendezvous.NewMemoryShardStore(), nil)

	persistStep(t, ctx, cm, 2, 1, 16)
	if cm.LatestValidStep() != 2 {
		t.Fatalf("latest = %d, want 2", cm.LatestValidStep())
	}
	if err := cm.BeginStep(3, 2, 16); err != nil {
		t.Fatal(err)
	}
	if _, _, err := cm.PersistShard(ctx, 3, 0, []byte("partial-step-3"), "w"); err != nil {
		t.Fatal(err)
	}
	persistStep(t, ctx, cm, 4, 1, 16)

	if cm.LatestValidStep() != 4 {
		t.Fatalf("latest = %d, want 4", cm.LatestValidStep())
	}
	if got := cm.ValidSteps(); len(got) != 2 || got[0] != 2 || got[1] != 4 {
		t.Fatalf("ValidSteps = %v, want [2 4]", got)
	}
}

func TestFileShardStoreWritesDurableShards(t *testing.T) {
	ctx := context.Background()
	dir := t.TempDir()
	store, err := rendezvous.NewFileShardStore(dir)
	if err != nil {
		t.Fatalf("NewFileShardStore: %v", err)
	}
	cm := rendezvous.NewCheckpointManager(store, nil)
	persistStep(t, ctx, cm, 9, 2, 128)

	for rank := 0; rank < 2; rank++ {
		path := filepath.Join(dir, "step-9", "shard-"+itoa(rank)+".bin")
		info, statErr := os.Stat(path)
		if statErr != nil {
			t.Fatalf("durable shard file missing: %v", statErr)
		}
		if info.Size() == 0 {
			t.Fatalf("shard file %s is empty", path)
		}
	}
	reopened, err := rendezvous.NewFileShardStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	data, checksum, err := reopened.ReadShard(ctx, 9, 0)
	if err != nil {
		t.Fatalf("reopen ReadShard: %v", err)
	}
	if checksum != rendezvous.ChecksumSHA256(data) {
		t.Fatal("file store checksum does not match recomputation")
	}
	if err := cm.VerifyStep(ctx, 9); err != nil {
		t.Fatalf("VerifyStep on file store: %v", err)
	}
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [20]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}
