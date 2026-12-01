// Command usage is a zero-dependency end-to-end smoke demo for the
// rendezvous package: four workers form a view, commit a sharded checkpoint,
// one worker is evicted (elastic scale-in), the survivors re-rendezvous at
// world size three, and the latest valid checkpoint is deterministically
// reshared 4 -> 3 with checksum verification.
package main

import (
	"bytes"
	"context"
	"fmt"
	"os"
	"time"

	"prescreen.local/ps-61053c8ea1/rendezvous"
)

func pattern(data []byte, step int64, offset int64) {
	for i := range data {
		data[i] = byte((step*31 + offset + int64(i)) & 0xff)
	}
}

func main() {
	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()

	store := rendezvous.NewMemoryShardStore()
	checkpoints := rendezvous.NewCheckpointManager(store, nil)
	coord, err := rendezvous.NewCoordinator(rendezvous.Config{
		MinNodes:         3,
		MaxNodes:         5,
		JoinTimeout:      100 * time.Millisecond,
		HeartbeatTimeout: 400 * time.Millisecond,
		SweepInterval:    5 * time.Millisecond,
		Checkpoints:      checkpoints,
		EventHandler: func(ev rendezvous.Event) {
			if ev.Type == rendezvous.EvRoundClosed && ev.View != nil {
				fmt.Printf("[event] round %d closed reason=%s worldSize=%d\n",
					ev.View.RoundID, ev.View.Reason, ev.View.WorldSize)
			}
		},
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, "coordinator:", err)
		os.Exit(1)
	}
	defer coord.Close()

	// 1. Four workers join the initial round and converge on view 1.
	workerIDs := []string{"worker-0", "worker-1", "worker-2", "worker-3"}
	handles := make([]*rendezvous.JoinHandle, len(workerIDs))
	for i, id := range workerIDs {
		handles[i], err = coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id + "-s1"})
		if err != nil {
			fatal(err)
		}
	}
	view1, err := handles[0].Wait(ctx)
	if err != nil {
		fatal(err)
	}
	fmt.Printf("view1: round=%d worldSize=%d ranks=", view1.RoundID, view1.WorldSize)
	for _, node := range view1.Nodes {
		fmt.Printf("%s->%d ", node.NodeID, node.Rank)
	}
	fmt.Println()

	// 2. All ranks persist their shards for global step 1; the step atomically
	// becomes latestValidCheckpointStep only after every shard verifies.
	const totalBytes int64 = 2048
	const step int64 = 1
	if err := checkpoints.BeginStep(step, view1.WorldSize, totalBytes); err != nil {
		fatal(err)
	}
	layout := rendezvous.PartitionRanges(totalBytes, view1.WorldSize)
	for rank := 0; rank < view1.WorldSize; rank++ {
		rng := layout[rank]
		shard := make([]byte, rng.Len())
		pattern(shard, step, rng.Start)
		if _, _, err := checkpoints.PersistShard(ctx, step, rank, shard, view1.Nodes[rank].NodeID); err != nil {
			fatal(err)
		}
	}
	fmt.Printf("checkpoint step %d valid; latestValidCheckpointStep=%d\n", step, checkpoints.LatestValidStep())

	// 3. A dirty partial step is recorded but can never produce a plan.
	if err := checkpoints.BeginStep(2, 3, totalBytes); err != nil {
		fatal(err)
	}
	partial := make([]byte, layout[0].Len())
	pattern(partial, 2, layout[0].Start)
	if _, _, err := checkpoints.PersistShard(ctx, 2, 0, partial, "worker-0"); err != nil {
		fatal(err)
	}
	partialMeta, _ := checkpoints.GetStep(2)
	if _, err := rendezvous.BuildReshardPlan(partialMeta, 3); err != nil {
		fmt.Printf("dirty checkpoint correctly rejected: %v\n", err)
	}

	// 4. Elastic scale-in: worker-3 is evicted; the old generation is fenced.
	if err := coord.EvictNode("worker-3"); err != nil {
		fatal(err)
	}
	if err := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "worker-0", RoundID: view1.RoundID}); err != nil {
		fmt.Printf("stale heartbeat from round %d rejected: %v\n", view1.RoundID, err)
	}

	// 5. Survivors re-rendezvous into round 2 with dense ranks [0..2].
	survivors := []string{"worker-0", "worker-1", "worker-2"}
	nextHandles := make([]*rendezvous.JoinHandle, len(survivors))
	for i, id := range survivors {
		nextHandles[i], err = coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id + "-s2"})
		if err != nil {
			fatal(err)
		}
	}
	view2, err := nextHandles[0].Wait(ctx)
	if err != nil {
		fatal(err)
	}
	fmt.Printf("view2: round=%d parent=%d change=%s worldSize=%d ranks=", view2.RoundID, view2.ParentRoundID, view2.Change, view2.WorldSize)
	for _, node := range view2.Nodes {
		fmt.Printf("%s->%d ", node.NodeID, node.Rank)
	}
	fmt.Println()

	// 6. Deterministic 4 -> 3 reshard from the latest valid checkpoint with
	// full checksum verification, then reconstruct the logical byte stream.
	plan, reshards, err := checkpoints.LoadLatestResharded(ctx, view2.WorldSize)
	if err != nil {
		fatal(err)
	}
	var rebuilt bytes.Buffer
	for _, shard := range reshards {
		rebuilt.Write(shard.Data)
	}
	expected := make([]byte, totalBytes)
	pattern(expected, step, 0)
	if !bytes.Equal(rebuilt.Bytes(), expected) {
		fmt.Fprintln(os.Stderr, "reshard reconstruction mismatch")
		os.Exit(1)
	}
	fmt.Printf("reshard plan %s: %d->%d, %d entries; reconstruction verified (%d bytes)\n",
		plan.PlanID, plan.OldWorldSize, plan.NewWorldSize, len(plan.Entries), rebuilt.Len())
	fmt.Println("DEMO OK")
}

func fatal(err error) {
	fmt.Fprintln(os.Stderr, "demo failed:", err)
	os.Exit(1)
}
