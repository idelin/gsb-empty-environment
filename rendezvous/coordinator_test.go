package rendezvous_test

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-61053c8ea1/rendezvous"
)

func testRendezvousConfig() rendezvous.Config {
	return rendezvous.Config{
		MinNodes:         2,
		MaxNodes:         8,
		JoinTimeout:      80 * time.Millisecond,
		HeartbeatTimeout: 250 * time.Millisecond,
		SweepInterval:    2 * time.Millisecond,
	}
}

func newTestCoordinator(t *testing.T, cfg rendezvous.Config) *rendezvous.Coordinator {
	t.Helper()
	coord, err := rendezvous.NewCoordinator(cfg)
	if err != nil {
		t.Fatalf("NewCoordinator: %v", err)
	}
	t.Cleanup(func() { _ = coord.Close() })
	return coord
}

func joinNode(t *testing.T, ctx context.Context, coord *rendezvous.Coordinator, id string) *rendezvous.JoinHandle {
	t.Helper()
	handle, err := coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id + "-session"})
	if err != nil {
		t.Fatalf("Join(%s): %v", id, err)
	}
	return handle
}

func waitHandleView(t *testing.T, handle *rendezvous.JoinHandle) *rendezvous.View {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	view, err := handle.Wait(ctx)
	if err != nil {
		t.Fatalf("Wait(round=%d): %v", handle.RoundID(), err)
	}
	return view
}

func waitForViewCount(t *testing.T, coord *rendezvous.Coordinator, count int) []*rendezvous.View {
	t.Helper()
	deadline := time.Now().Add(6 * time.Second)
	for time.Now().Before(deadline) {
		views := coord.Views()
		if len(views) >= count {
			return views
		}
		time.Sleep(5 * time.Millisecond)
	}
	views := coord.Views()
	t.Fatalf("timed out waiting for %d closed views, got %d", count, len(views))
	return nil
}

func assertDenseRanks(t *testing.T, view *rendezvous.View) {
	t.Helper()
	if view == nil {
		t.Fatal("nil view")
	}
	if view.WorldSize != len(view.Nodes) {
		t.Fatalf("WorldSize=%d but %d nodes", view.WorldSize, len(view.Nodes))
	}
	seen := make(map[int]string, view.WorldSize)
	for _, node := range view.Nodes {
		if node.Rank < 0 || node.Rank >= view.WorldSize {
			t.Fatalf("node %s has rank %d outside [0,%d)", node.NodeID, node.Rank, view.WorldSize)
		}
		if owner, dup := seen[node.Rank]; dup {
			t.Fatalf("duplicate rank %d assigned to %s and %s", node.Rank, owner, node.NodeID)
		}
		seen[node.Rank] = node.NodeID
		if view.Nodes[node.Rank].NodeID != node.NodeID {
			t.Fatalf("Nodes slice is not rank-ordered at rank %d", node.Rank)
		}
	}
	for rank := 0; rank < view.WorldSize; rank++ {
		if _, ok := seen[rank]; !ok {
			t.Fatalf("rank %d missing from view round %d", rank, view.RoundID)
		}
	}
}

func fillDeterministicPattern(data []byte, step int64, globalStart int64) {
	for i := range data {
		data[i] = byte((step*31 + globalStart + int64(i)) & 0xff)
	}
}

func TestRoundClosesAtMinNodesAndJoinTimeoutWindow(t *testing.T) {
	coord := newTestCoordinator(t, testRendezvousConfig())
	ctx := context.Background()

	start := time.Now()
	handleB := joinNode(t, ctx, coord, "node-b")
	handleA := joinNode(t, ctx, coord, "node-a")
	viewB := waitHandleView(t, handleB)
	viewA := waitHandleView(t, handleA)
	elapsed := time.Since(start)

	if viewA != viewB {
		t.Fatal("both joiners must observe the same View pointer")
	}
	view := viewA
	if view.RoundID != 1 {
		t.Fatalf("first round id = %d, want 1", view.RoundID)
	}
	if view.WorldSize != 2 {
		t.Fatalf("WorldSize = %d, want 2", view.WorldSize)
	}
	if view.Reason != rendezvous.CloseJoinTimeout {
		t.Fatalf("close reason = %q, want %q", view.Reason, rendezvous.CloseJoinTimeout)
	}
	if elapsed < 60*time.Millisecond {
		t.Fatalf("round closed after %v, before the join timeout window", elapsed)
	}
	if elapsed > 3*time.Second {
		t.Fatalf("round closure took too long: %v", elapsed)
	}
	assertDenseRanks(t, view)
	if view.Nodes[0].NodeID != "node-a" || view.Nodes[1].NodeID != "node-b" {
		t.Fatalf("deterministic rank order = %s, %s", view.Nodes[0].NodeID, view.Nodes[1].NodeID)
	}
	if view.Nodes[0].Rank != 0 || view.Nodes[1].Rank != 1 {
		t.Fatalf("ranks not contiguous: %d, %d", view.Nodes[0].Rank, view.Nodes[1].Rank)
	}
}

func TestRoundClosesImmediatelyAtMaxNodes(t *testing.T) {
	cfg := testRendezvousConfig()
	cfg.MinNodes = 2
	cfg.MaxNodes = 3
	cfg.JoinTimeout = 5 * time.Second
	coord := newTestCoordinator(t, cfg)
	ctx := context.Background()

	joinNode(t, ctx, coord, "node-a")
	joinNode(t, ctx, coord, "node-b")
	start := time.Now()
	handleC := joinNode(t, ctx, coord, "node-c")
	view := waitHandleView(t, handleC)
	elapsed := time.Since(start)

	if view.Reason != rendezvous.CloseMaxNodes {
		t.Fatalf("reason = %q, want max_nodes", view.Reason)
	}
	if view.WorldSize != 3 {
		t.Fatalf("WorldSize = %d, want 3", view.WorldSize)
	}
	if elapsed > 500*time.Millisecond {
		t.Fatalf("max-nodes closure not atomic/fast: %v", elapsed)
	}
	assertDenseRanks(t, view)
}

func TestStaleHeartbeatAndCommitAreFencedAfterLeave(t *testing.T) {
	coord := newTestCoordinator(t, testRendezvousConfig())
	ctx := context.Background()
	ids := []string{"node-a", "node-b", "node-c", "node-d"}
	handles := make([]*rendezvous.JoinHandle, len(ids))
	for i, id := range ids {
		handles[i] = joinNode(t, ctx, coord, id)
	}
	first := waitHandleView(t, handles[0])
	for _, h := range handles[1:] {
		if v := waitHandleView(t, h); v.RoundID != first.RoundID {
			t.Fatalf("joiners split across rounds: %d vs %d", v.RoundID, first.RoundID)
		}
	}
	if first.WorldSize != 4 {
		t.Fatalf("initial size = %d, want 4", first.WorldSize)
	}
	rankA, _ := first.RankOf("node-a")

	if _, err := coord.CommitGradients(rendezvous.GradientCommit{
		RoundID: first.RoundID, NodeID: "node-a", Rank: rankA, Step: 100,
	}); err != nil {
		t.Fatalf("commit on governing view rejected: %v", err)
	}

	if err := coord.Leave(rendezvous.LeaveRequest{NodeID: "node-c", RoundID: first.RoundID}); err != nil {
		t.Fatalf("Leave: %v", err)
	}

	err := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "node-a", RoundID: first.RoundID})
	if !errors.Is(err, rendezvous.ErrStaleRound) {
		t.Fatalf("old heartbeat error = %v, want ErrStaleRound", err)
	}
	_, err = coord.CommitGradients(rendezvous.GradientCommit{
		RoundID: first.RoundID, NodeID: "node-a", Rank: rankA, Step: 101,
	})
	if !errors.Is(err, rendezvous.ErrStaleRound) {
		t.Fatalf("old gradient commit error = %v, want ErrStaleRound", err)
	}
	if err := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "ghost", RoundID: 9999}); !errors.Is(err, rendezvous.ErrStaleRound) {
		t.Fatalf("unknown round heartbeat error = %v, want ErrStaleRound", err)
	}

	// Survivors re-join the new epoch; the leaving node stays out.
	nextHandles := map[string]*rendezvous.JoinHandle{}
	for _, id := range []string{"node-a", "node-b", "node-d"} {
		nextHandles[id] = joinNode(t, ctx, coord, id)
	}
	var second *rendezvous.View
	for _, h := range nextHandles {
		v := waitHandleView(t, h)
		if second == nil {
			second = v
		} else if v.RoundID != second.RoundID {
			t.Fatal("survivors did not converge on the same new round")
		}
	}
	if second.RoundID != first.RoundID+1 {
		t.Fatalf("round id = %d, want %d", second.RoundID, first.RoundID+1)
	}
	if second.ParentRoundID != first.RoundID || second.Change != rendezvous.ChangeLeave {
		t.Fatalf("new view lineage = parent %d change %q, want parent %d leave", second.ParentRoundID, second.Change, first.RoundID)
	}
	if second.WorldSize != 3 {
		t.Fatalf("new size = %d, want 3", second.WorldSize)
	}
	assertDenseRanks(t, second)
	if _, present := second.RankOf("node-c"); present {
		t.Fatal("leaving node still present in new view")
	}
	for _, want := range []string{"node-a", "node-b", "node-d"} {
		if _, ok := second.RankOf(want); !ok {
			t.Fatalf("survivor %s missing from new view", want)
		}
	}

	rankA2, _ := second.RankOf("node-a")
	if err := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "node-a", RoundID: second.RoundID}); err != nil {
		t.Fatalf("heartbeat on new round rejected: %v", err)
	}
	if _, err := coord.CommitGradients(rendezvous.GradientCommit{
		RoundID: second.RoundID, NodeID: "node-a", Rank: rankA2, Step: 200,
	}); err != nil {
		t.Fatalf("commit on new round rejected: %v", err)
	}
	if _, err := coord.CommitGradients(rendezvous.GradientCommit{
		RoundID: second.RoundID, NodeID: "node-a", Rank: 99, Step: 201,
	}); !errors.Is(err, rendezvous.ErrInvalidRank) {
		t.Fatalf("out-of-range rank error = %v, want ErrInvalidRank", err)
	}
	if _, err := coord.CommitGradients(rendezvous.GradientCommit{
		RoundID: second.RoundID, NodeID: "node-b", Rank: rankA2, Step: 202,
	}); !errors.Is(err, rendezvous.ErrRankMismatch) {
		t.Fatalf("rank ownership error = %v, want ErrRankMismatch", err)
	}

	views := coord.Views()
	if len(views) != 2 || views[0].RoundID != 1 || views[1].RoundID != 2 {
		t.Fatalf("view history wrong: %+v", views)
	}
}

func TestHeartbeatTimeoutTriggersFailureEpochAndRestartConverges(t *testing.T) {
	cfg := testRendezvousConfig()
	cfg.MinNodes = 2
	cfg.JoinTimeout = 60 * time.Millisecond
	cfg.HeartbeatTimeout = 120 * time.Millisecond
	cfg.SweepInterval = 2 * time.Millisecond
	coord := newTestCoordinator(t, cfg)
	ctx := context.Background()

	for _, id := range []string{"node-0", "node-1", "node-2"} {
		joinNode(t, ctx, coord, id)
	}
	first := waitForViewCount(t, coord, 1)[0]
	if first.WorldSize != 3 {
		t.Fatalf("initial size = %d, want 3", first.WorldSize)
	}

	// No heartbeats: the sweeper must declare all three dead and open a
	// failure epoch (round 2 stays forming until restarted nodes join).
	waitForFormingRound(t, coord, 2)

	// Two nodes restart with the same stable IDs and converge on round 2.
	for _, id := range []string{"node-0", "node-1"} {
		joinNode(t, ctx, coord, id)
	}
	views := waitForViewCount(t, coord, 2)
	second := views[1]
	if second.Change != rendezvous.ChangeFailure || second.ParentRoundID != first.RoundID {
		t.Fatalf("failure epoch lineage wrong: change=%q parent=%d", second.Change, second.ParentRoundID)
	}
	if second.WorldSize != 2 {
		t.Fatalf("restarted view size = %d, want 2", second.WorldSize)
	}
	assertDenseRanks(t, second)
	if _, ok := second.RankOf("node-2"); ok {
		t.Fatal("non-restarted failed node leaked into the new view")
	}

	var sawFailureEvent bool
	for _, ev := range coord.EventLog() {
		if ev.Type == rendezvous.EvNodeFailed && ev.NodeID == "node-1" {
			sawFailureEvent = true
		}
	}
	if !sawFailureEvent {
		t.Fatal("missing EvNodeFailed event for dead node")
	}
}

func TestPartialFailureSurvivorsFencedAndRerendezvous(t *testing.T) {
	cfg := testRendezvousConfig()
	cfg.MinNodes = 2
	cfg.MaxNodes = 6
	cfg.JoinTimeout = 70 * time.Millisecond
	cfg.HeartbeatTimeout = 150 * time.Millisecond
	cfg.SweepInterval = 2 * time.Millisecond
	coord := newTestCoordinator(t, cfg)
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	ids := []string{"surv-0", "surv-1", "dead-2", "surv-3"}
	handles := make([]*rendezvous.JoinHandle, len(ids))
	for i, id := range ids {
		handles[i] = joinNode(t, ctx, coord, id)
	}
	first := waitHandleView(t, handles[0])
	for _, handle := range handles[1:] {
		if view := waitHandleView(t, handle); view.RoundID != first.RoundID {
			t.Fatal("initial nodes split across rounds")
		}
	}

	hbCtx, hbCancel := context.WithCancel(ctx)
	defer hbCancel()
	var hbWG sync.WaitGroup
	stopHeartbeats := make(map[string]context.CancelFunc, len(ids))
	for _, id := range ids {
		nodeID := id
		hbChild, stop := context.WithCancel(hbCtx)
		stopHeartbeats[nodeID] = stop
		hbWG.Add(1)
		go func() {
			defer hbWG.Done()
			ticker := time.NewTicker(10 * time.Millisecond)
			defer ticker.Stop()
			for {
				select {
				case <-hbChild.Done():
					return
				case <-ticker.C:
					_ = coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: nodeID, RoundID: first.RoundID})
				}
			}
		}()
	}

	// Let liveness traffic settle, then crash dead-2 by stopping its heartbeat.
	time.Sleep(120 * time.Millisecond)
	stopHeartbeats["dead-2"]()

	waitForFormingRound(t, coord, 2)
	if err := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "surv-0", RoundID: first.RoundID}); !errors.Is(err, rendezvous.ErrStaleRound) {
		t.Fatalf("survivor heartbeat after failure epoch = %v, want ErrStaleRound", err)
	}

	// The three survivors re-join the failure epoch and form a size-3 view.
	for _, id := range []string{"surv-0", "surv-1", "surv-3"} {
		joinNode(t, ctx, coord, id)
	}
	views := waitForViewCount(t, coord, 2)
	second := views[1]
	if second.Change != rendezvous.ChangeFailure || second.WorldSize != 3 {
		t.Fatalf("survivor view wrong: change=%q size=%d", second.Change, second.WorldSize)
	}
	assertDenseRanks(t, second)
	if _, ok := second.RankOf("dead-2"); ok {
		t.Fatal("crashed node remained in the rerendezvoused view")
	}
	hbCancel()
	hbWG.Wait()
}

func waitForFormingRound(t *testing.T, coord *rendezvous.Coordinator, roundID uint64) {
	t.Helper()
	deadline := time.Now().Add(4 * time.Second)
	for time.Now().Before(deadline) {
		if stats := coord.Stats(); stats.FormingRound == roundID {
			return
		}
		time.Sleep(5 * time.Millisecond)
	}
	t.Fatalf("timed out waiting for forming round %d (stats=%+v)", roundID, coord.Stats())
}

func TestCoordinatorCloseUnblocksWaitingJoin(t *testing.T) {
	cfg := testRendezvousConfig()
	cfg.MinNodes = 10
	cfg.MaxNodes = 20
	coord, err := rendezvous.NewCoordinator(cfg)
	if err != nil {
		t.Fatalf("NewCoordinator: %v", err)
	}
	handle := joinNode(t, context.Background(), coord, "lonely")
	result := make(chan error, 1)
	go func() {
		_, waitErr := handle.Wait(context.Background())
		result <- waitErr
	}()
	time.Sleep(50 * time.Millisecond)
	if err := coord.Close(); err != nil {
		t.Fatalf("Close: %v", err)
	}
	select {
	case waitErr := <-result:
		if !errors.Is(waitErr, rendezvous.ErrCoordinatorClosed) {
			t.Fatalf("Wait after Close error = %v, want ErrCoordinatorClosed", waitErr)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Close did not unblock JoinHandle.Wait")
	}
}

func TestInvalidConfigRejected(t *testing.T) {
	if _, err := rendezvous.NewCoordinator(rendezvous.Config{MinNodes: 5, MaxNodes: 2}); !errors.Is(err, rendezvous.ErrInvalidConfig) {
		t.Fatalf("bounds error = %v, want ErrInvalidConfig", err)
	}
	if _, err := rendezvous.NewCoordinator(rendezvous.Config{JoinTimeout: -1}); !errors.Is(err, rendezvous.ErrInvalidConfig) {
		t.Fatalf("timeout error = %v, want ErrInvalidConfig", err)
	}
}

func TestConcurrentJoinersAllSeeSameDenseView(t *testing.T) {
	cfg := testRendezvousConfig()
	cfg.MinNodes = 8
	cfg.MaxNodes = 32
	cfg.JoinTimeout = 120 * time.Millisecond
	coord := newTestCoordinator(t, cfg)
	ctx := context.Background()

	const n = 24
	var wg sync.WaitGroup
	views := make(chan *rendezvous.View, n)
	errs := make(chan error, n)
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			id := fmt.Sprintf("concurrent-%02d", i)
			handle, joinErr := coord.Join(ctx, rendezvous.JoinRequest{NodeID: id})
			if joinErr != nil {
				errs <- joinErr
				return
			}
			view, waitErr := waitHandleViewErr(handle)
			if waitErr != nil {
				errs <- waitErr
				return
			}
			views <- view
		}(i)
	}
	wg.Wait()
	close(views)
	close(errs)
	for err := range errs {
		if err != nil {
			t.Fatalf("concurrent joiner error: %v", err)
		}
	}
	var shared *rendezvous.View
	count := 0
	for view := range views {
		count++
		if shared == nil {
			shared = view
		} else if view.RoundID != shared.RoundID {
			t.Fatalf("concurrent joiners observed different rounds: %d vs %d", view.RoundID, shared.RoundID)
		}
	}
	if count != n {
		t.Fatalf("observed %d views, want %d", count, n)
	}
	if shared.WorldSize != n {
		t.Fatalf("shared view size = %d, want %d", shared.WorldSize, n)
	}
	assertDenseRanks(t, shared)
}

func waitHandleViewErr(handle *rendezvous.JoinHandle) (*rendezvous.View, error) {
	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()
	return handle.Wait(ctx)
}
