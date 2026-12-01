package rendezvous_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-61053c8ea1/rendezvous"
)

// viewRecorder collects events and forwards closed views to a checkpoint
// driver. The view channel send is non-blocking so a slow consumer can never
// stall coordinator event dispatch; authoritative state comes from coord.Views.
type viewRecorder struct {
	mu      sync.Mutex
	events  []rendezvous.Event
	views   chan *rendezvous.View
	dropped atomic.Int64
}

func newViewRecorder(buffer int) *viewRecorder {
	return &viewRecorder{views: make(chan *rendezvous.View, buffer)}
}

func (r *viewRecorder) handle(ev rendezvous.Event) {
	r.mu.Lock()
	r.events = append(r.events, ev)
	r.mu.Unlock()
	if ev.Type == rendezvous.EvRoundClosed && ev.View != nil {
		select {
		case r.views <- ev.View:
		default:
			r.dropped.Add(1)
		}
	}
}

func (r *viewRecorder) countType(typ rendezvous.EventType) int {
	r.mu.Lock()
	defer r.mu.Unlock()
	count := 0
	for _, ev := range r.events {
		if ev.Type == typ {
			count++
		}
	}
	return count
}

type chaosMetrics struct {
	staleHeartbeats atomic.Int64
	okHeartbeats    atomic.Int64
	staleCommits    atomic.Int64
	okCommits       atomic.Int64
	joinCalls       atomic.Int64
	exitStaleHB     atomic.Int64
	exitStaleCommit atomic.Int64
	exitOther       atomic.Int64
	exitCtx         atomic.Int64
}

type chaosNode struct {
	id         string
	sessionID  string
	sessionNum uint64
	coord      *rendezvous.Coordinator
	metrics    *chaosMetrics
	cancel     context.CancelFunc
	wg         sync.WaitGroup
	alive      atomic.Bool
}

var chaosSessionCounter atomic.Uint64

func startChaosNode(parent context.Context, coord *rendezvous.Coordinator, id string, metrics *chaosMetrics) *chaosNode {
	ctx, cancel := context.WithCancel(parent)
	session := chaosSessionCounter.Add(1)
	node := &chaosNode{
		id:         id,
		sessionID:  fmt.Sprintf("%s-sess-%d", id, session),
		sessionNum: session,
		coord:      coord,
		metrics:    metrics,
		cancel:     cancel,
	}
	node.alive.Store(true)
	node.wg.Add(1)
	go node.run(ctx)
	return node
}

// stop simulates a process crash: cancels the node context and waits for its
// goroutine to fully exit so a restart with the same NodeID never runs two
// concurrent loops.
func (n *chaosNode) stop() {
	n.cancel()
	n.wg.Wait()
	n.alive.Store(false)
}

func (n *chaosNode) run(ctx context.Context) {
	defer n.wg.Done()
	for ctx.Err() == nil {
		n.metrics.joinCalls.Add(1)
		handle, err := n.coord.Join(ctx, rendezvous.JoinRequest{NodeID: n.id, SessionID: n.sessionID})
		if err != nil {
			if ctx.Err() != nil || errors.Is(err, rendezvous.ErrCoordinatorClosed) {
				return
			}
			select {
			case <-ctx.Done():
				return
			case <-time.After(5 * time.Millisecond):
			}
			continue
		}
		view, err := handle.Wait(ctx)
		if err != nil {
			return
		}
		n.runEpoch(ctx, view)
	}
}

func (n *chaosNode) runEpoch(ctx context.Context, view *rendezvous.View) {
	heartbeatTicker := time.NewTicker(12 * time.Millisecond)
	defer heartbeatTicker.Stop()
	commitTicker := time.NewTicker(25 * time.Millisecond)
	defer commitTicker.Stop()
	commitStep := int64(view.RoundID*1000 + n.sessionNum%100)

	for {
		select {
		case <-ctx.Done():
			n.metrics.exitCtx.Add(1)
			return
		case <-heartbeatTicker.C:
			err := n.coord.Heartbeat(rendezvous.HeartbeatRequest{
				NodeID: n.id, RoundID: view.RoundID, SessionID: n.sessionID,
			})
			if err == nil {
				n.metrics.okHeartbeats.Add(1)
				continue
			}
			if errors.Is(err, rendezvous.ErrStaleRound) {
				n.metrics.staleHeartbeats.Add(1)
				n.metrics.exitStaleHB.Add(1)
			}
			// Any fencing/membership error forces a fresh rendezvous.
			return
		case <-commitTicker.C:
			rank, ok := view.RankOf(n.id)
			if !ok {
				return
			}
			commitStep++
			_, err := n.coord.CommitGradients(rendezvous.GradientCommit{
				RoundID: view.RoundID, NodeID: n.id, Rank: rank, Step: int64(commitStep),
			})
			if err == nil {
				n.metrics.okCommits.Add(1)
			} else if errors.Is(err, rendezvous.ErrStaleRound) {
				n.metrics.staleCommits.Add(1)
				n.metrics.exitStaleCommit.Add(1)
				return
			} else {
				n.metrics.exitOther.Add(1)
				return
			}
		}
	}
}

// runChaosCheckpointCycle persists one shard per rank of the given view. Every
// third cycle deliberately omits one shard to simulate a node crashing
// mid-checkpoint; such a step must never become valid.
func runChaosCheckpointCycle(cm *rendezvous.CheckpointManager, view *rendezvous.View, seq int64, skippedMu *sync.Mutex, skipped []int64) ([]int64, error) {
	ctx := context.Background()
	step := seq
	const totalBytes int64 = 4096
	if err := cm.BeginStep(step, view.WorldSize, totalBytes); err != nil {
		return skipped, err
	}
	layout := rendezvous.PartitionRanges(totalBytes, view.WorldSize)
	partial := seq%3 == 0
	skipRank := -1
	if partial {
		skipRank = int(seq % int64(view.WorldSize))
	}

	var wg sync.WaitGroup
	errCh := make(chan error, view.WorldSize)
	for rank := 0; rank < view.WorldSize; rank++ {
		if rank == skipRank {
			continue
		}
		wg.Add(1)
		go func(rank int) {
			defer wg.Done()
			rng := layout[rank]
			data := make([]byte, rng.Len())
			fillDeterministicPattern(data, step, rng.Start)
			if _, _, err := cm.PersistShard(ctx, step, rank, data, view.Nodes[rank].NodeID); err != nil {
				errCh <- err
			}
		}(rank)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			return skipped, err
		}
	}
	if partial {
		skippedMu.Lock()
		skipped = append(skipped, step)
		skippedMu.Unlock()
	}
	return skipped, nil
}

func TestChaosFaultInjectionElasticRendezvousAndCheckpoint(t *testing.T) {
	recorder := newViewRecorder(1024)
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)
	cfg := rendezvous.Config{
		MinNodes:         3,
		MaxNodes:         8,
		JoinTimeout:      90 * time.Millisecond,
		HeartbeatTimeout: 300 * time.Millisecond,
		SweepInterval:    5 * time.Millisecond,
		EventHandler:     recorder.handle,
		Checkpoints:      cm,
	}
	coord, err := rendezvous.NewCoordinator(cfg)
	if err != nil {
		t.Fatalf("NewCoordinator: %v", err)
	}

	rootCtx, rootCancel := context.WithCancel(context.Background())
	defer rootCancel()
	metrics := &chaosMetrics{}
	const initialNodes = 6
	nodes := make(map[string]*chaosNode, initialNodes)
	var nodesMu sync.Mutex
	for i := 0; i < initialNodes; i++ {
		id := fmt.Sprintf("node-%02d", i)
		nodes[id] = startChaosNode(rootCtx, coord, id, metrics)
	}

	var cpWG sync.WaitGroup
	driverCtx, driverCancel := context.WithCancel(context.Background())
	defer driverCancel()
	var cycleSeq atomic.Int64
	var skippedMu sync.Mutex
	skippedSteps := make([]int64, 0)
	cpErrCh := make(chan error, 64)
	cpWG.Add(1)
	go func() {
		defer cpWG.Done()
		for {
			select {
			case <-driverCtx.Done():
				return
			case view := <-recorder.views:
				seq := cycleSeq.Add(1)
				updated, cycleErr := runChaosCheckpointCycle(cm, view, seq, &skippedMu, skippedSteps)
				skippedMu.Lock()
				skippedSteps = updated
				skippedMu.Unlock()
				if cycleErr != nil {
					select {
					case cpErrCh <- cycleErr:
					default:
					}
				}
			}
		}
	}()

	// Wait for the initial six-node consensus.
	deadline := time.Now().Add(8 * time.Second)
	for time.Now().Before(deadline) {
		views := coord.Views()
		if len(views) > 0 && views[0].WorldSize == initialNodes {
			break
		}
		time.Sleep(10 * time.Millisecond)
	}
	if first := coord.Views(); len(first) == 0 || first[0].WorldSize != initialNodes {
		t.Fatalf("initial six-node consensus not reached: stats=%+v", coord.Stats())
	}

	// Frequent disconnect / restart chaos for ~9 seconds.
	rng := rand.New(rand.NewSource(20261202))
	chaosDeadline := time.Now().Add(9 * time.Second)
	tick := 0
	for time.Now().Before(chaosDeadline) {
		time.Sleep(170 * time.Millisecond)
		tick++
		nodesMu.Lock()
		alive := make([]string, 0, len(nodes))
		dead := make([]string, 0, len(nodes))
		for id, node := range nodes {
			if node.alive.Load() {
				alive = append(alive, id)
			} else {
				dead = append(dead, id)
			}
		}

		killCount := 1
		if rng.Intn(100) < 30 && len(alive) > 1 {
			killCount = 2
		}
		for k := 0; k < killCount && len(alive) > 0; k++ {
			victim := alive[rng.Intn(len(alive))]
			alive = removeString(alive, victim)
			nodes[victim].stop()
		}

		restartCount := 0
		if len(dead) > 0 && rng.Intn(100) < 70 {
			restartCount = 1
			if rng.Intn(100) < 25 && len(dead) > 1 {
				restartCount = 2
			}
		}
		for k := 0; k < restartCount && len(dead) > 0; k++ {
			id := dead[rng.Intn(len(dead))]
			dead = removeString(dead, id)
			nodes[id].stop()
			nodes[id] = startChaosNode(rootCtx, coord, id, metrics)
		}
		nodesMu.Unlock()
	}

	// Tear down all node loops, then the checkpoint driver and coordinator.
	rootCancel()
	nodesMu.Lock()
	for _, node := range nodes {
		node.stop()
	}
	nodesMu.Unlock()
	driverCancel()
	cpWG.Wait()
	close(cpErrCh)
	for cpErr := range cpErrCh {
		if cpErr != nil {
			t.Errorf("checkpoint cycle error: %v", cpErr)
		}
	}
	if err := coord.Close(); err != nil {
		t.Fatalf("coord.Close: %v", err)
	}

	views := coord.Views()
	t.Logf("chaos summary: views=%d staleHB=%d staleCommit=%d okHB=%d okCommit=%d validSteps=%v skipped=%d events(rejectedHB=%d rejectedCommit=%d failed=%d)",
		len(views),
		metrics.staleHeartbeats.Load(), metrics.staleCommits.Load(),
		metrics.okHeartbeats.Load(), metrics.okCommits.Load(),
		cm.ValidSteps(), len(skippedSteps),
		recorder.countType(rendezvous.EvHeartbeatRejected),
		recorder.countType(rendezvous.EvCommitRejected),
		recorder.countType(rendezvous.EvNodeFailed),
	)
	t.Logf("chaos harness: joinCalls=%d exits(staleHB=%d staleCommit=%d other=%d ctx=%d) events(opened=%d joined=%d closed=%d fenced=%d)",
		metrics.joinCalls.Load(),
		metrics.exitStaleHB.Load(), metrics.exitStaleCommit.Load(), metrics.exitOther.Load(), metrics.exitCtx.Load(),
		recorder.countType(rendezvous.EvRoundOpened), recorder.countType(rendezvous.EvNodeJoined),
		recorder.countType(rendezvous.EvRoundClosed), recorder.countType(rendezvous.EvViewFenced),
	)

	if len(views) < 5 {
		t.Fatalf("expected many consensus views under chaos, got %d", len(views))
	}
	var previousRound uint64
	for index, view := range views {
		if view.RoundID <= previousRound {
			t.Fatalf("round ids not strictly increasing at view %d: %d after %d", index, view.RoundID, previousRound)
		}
		previousRound = view.RoundID
		assertDenseRanks(t, view)
		if view.WorldSize < cfg.MinNodes || view.WorldSize > cfg.MaxNodes {
			t.Fatalf("view round %d size %d outside [%d,%d]", view.RoundID, view.WorldSize, cfg.MinNodes, cfg.MaxNodes)
		}
	}

	if metrics.staleHeartbeats.Load() == 0 {
		t.Fatal("generation fencing never rejected a stale heartbeat during chaos")
	}
	if recorder.countType(rendezvous.EvHeartbeatRejected) == 0 {
		t.Fatal("coordinator emitted no heartbeat rejection events")
	}

	validSteps := cm.ValidSteps()
	if len(validSteps) < 2 {
		t.Fatalf("expected multiple fully persisted checkpoint steps, got %v", validSteps)
	}
	latestStep := cm.LatestValidStep()
	latestMeta, ok := cm.LatestValidMeta()
	if !ok || latestMeta.Step != latestStep {
		t.Fatalf("latest pointer %d inconsistent with meta %+v", latestStep, latestMeta)
	}

	skippedMu.Lock()
	skippedCopy := append([]int64(nil), skippedSteps...)
	skippedMu.Unlock()
	for _, step := range skippedCopy {
		meta, exists := cm.GetStep(step)
		if !exists {
			t.Fatalf("skipped step %d missing from manager", step)
		}
		if meta.Complete {
			t.Fatalf("partially persisted step %d was marked complete", step)
		}
		if _, err := rendezvous.BuildReshardPlan(meta, 2); !errors.Is(err, rendezvous.ErrCheckpointNotValid) {
			t.Fatalf("dirty step %d produced a reshard plan: %v", step, err)
		}
	}

	// Elastic restart: remap the newest valid checkpoint onto the final view
	// world size and prove the logical parameter bytes reconstruct exactly.
	finalView := views[len(views)-1]
	plan, shards, err := cm.LoadLatestResharded(context.Background(), finalView.WorldSize)
	if err != nil {
		t.Fatalf("LoadLatestResharded to worldSize %d: %v", finalView.WorldSize, err)
	}
	if plan.OldWorldSize != latestMeta.WorldSize || plan.NewWorldSize != finalView.WorldSize {
		t.Fatalf("reshard topology %d->%d does not match checkpoint %d and final view %d",
			plan.OldWorldSize, plan.NewWorldSize, latestMeta.WorldSize, finalView.WorldSize)
	}
	again, err := rendezvous.BuildReshardPlan(latestMeta, finalView.WorldSize)
	if err != nil {
		t.Fatal(err)
	}
	if again.PlanID != plan.PlanID {
		t.Fatalf("reshard plan id unstable: %s vs %s", again.PlanID, plan.PlanID)
	}
	assertReconstructedGlobal(t, latestMeta, shards)

	// The resharded output must equal the deterministic global pattern.
	var rebuilt []byte
	for _, shard := range shards {
		rebuilt = append(rebuilt, shard.Data...)
	}
	expected := make([]byte, latestMeta.TotalBytes)
	fillDeterministicPattern(expected, latestStep, 0)
	if !bytesEqual(rebuilt, expected) {
		t.Fatal("chaos reshard reconstruction diverged from the checkpoint byte stream")
	}
}

func TestConcurrentMixedLoadRaceAndInvariants(t *testing.T) {
	cfg := rendezvous.Config{
		MinNodes:         4,
		MaxNodes:         12,
		JoinTimeout:      60 * time.Millisecond,
		HeartbeatTimeout: time.Second,
		SweepInterval:    2 * time.Millisecond,
	}
	coord := newTestCoordinator(t, cfg)
	ctx, cancel := context.WithTimeout(context.Background(), 4*time.Second)
	defer cancel()

	var joinWG sync.WaitGroup
	for i := 0; i < 96; i++ {
		joinWG.Add(1)
		go func(i int) {
			defer joinWG.Done()
			id := fmt.Sprintf("storm-%03d", i)
			handle, err := coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id})
			if err != nil {
				return
			}
			waitCtx, waitCancel := context.WithTimeout(ctx, 2500*time.Millisecond)
			defer waitCancel()
			view, err := handle.Wait(waitCtx)
			if err != nil {
				return
			}
			for k := 0; k < 5; k++ {
				_ = coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: id, RoundID: view.RoundID})
				rank, ok := view.RankOf(id)
				if !ok {
					return
				}
				_, _ = coord.CommitGradients(rendezvous.GradientCommit{
					RoundID: view.RoundID, NodeID: id, Rank: rank, Step: int64(i*10 + k),
				})
				time.Sleep(2 * time.Millisecond)
			}
		}(i)
	}

	stopReaders := make(chan struct{})
	var readWG sync.WaitGroup
	for g := 0; g < 8; g++ {
		readWG.Add(1)
		go func() {
			defer readWG.Done()
			for {
				select {
				case <-stopReaders:
					return
				default:
				}
				_ = coord.Views()
				_ = coord.EventLog()
				_ = coord.Stats()
				if views := coord.Views(); len(views) > 0 {
					latest := views[len(views)-1]
					_ = coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: "reader-intruder", RoundID: latest.RoundID})
				}
				time.Sleep(time.Millisecond)
			}
		}()
	}

	joinWG.Wait()
	close(stopReaders)
	readWG.Wait()

	views := coord.Views()
	if len(views) < 4 {
		t.Fatalf("storm produced only %d views", len(views))
	}
	for _, view := range views {
		assertDenseRanks(t, view)
		if view.WorldSize < cfg.MinNodes || view.WorldSize > cfg.MaxNodes {
			t.Fatalf("storm view round %d size %d out of bounds", view.RoundID, view.WorldSize)
		}
	}
}

func TestConcurrentShardWritesCompleteAndReshard(t *testing.T) {
	ctx := context.Background()
	store := rendezvous.NewMemoryShardStore()
	cm := rendezvous.NewCheckpointManager(store, nil)
	const worldSize = 32
	const totalBytes = worldSize * 128
	if err := cm.BeginStep(1, worldSize, totalBytes); err != nil {
		t.Fatal(err)
	}
	layout := rendezvous.PartitionRanges(totalBytes, worldSize)

	var wg sync.WaitGroup
	errCh := make(chan error, worldSize)
	for rank := 0; rank < worldSize; rank++ {
		wg.Add(1)
		go func(rank int) {
			defer wg.Done()
			rng := layout[rank]
			data := make([]byte, rng.Len())
			fillDeterministicPattern(data, 1, rng.Start)
			if _, _, err := cm.PersistShard(ctx, 1, rank, data, fmt.Sprintf("worker-%02d", rank)); err != nil {
				errCh <- err
			}
		}(rank)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Errorf("concurrent PersistShard: %v", err)
		}
	}
	if cm.LatestValidStep() != 1 {
		t.Fatalf("LatestValidStep = %d, want 1", cm.LatestValidStep())
	}
	plan, shards, err := cm.LoadLatestResharded(ctx, 16)
	if err != nil {
		t.Fatalf("LoadLatestResharded 32->16: %v", err)
	}
	if len(plan.Entries) != 16 || len(shards) != 16 {
		t.Fatalf("plan/shards count = %d/%d, want 16/16", len(plan.Entries), len(shards))
	}
	meta, _ := cm.LatestValidMeta()
	assertReconstructedGlobal(t, meta, shards)
}

func removeString(items []string, target string) []string {
	out := items[:0]
	for _, item := range items {
		if item != target {
			out = append(out, item)
		}
	}
	return out
}

func bytesEqual(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// TestGenerationFencingConcurrentChurn deterministically hammers the
// generation fence: for every membership epoch it opens a replacement round
// first, then floods the old round with concurrent heartbeats and gradient
// commits. Every stale-generation call must be rejected with ErrStaleRound
// while the freshly closed generation accepts traffic and keeps dense ranks.
func TestGenerationFencingConcurrentChurn(t *testing.T) {
	cfg := rendezvous.Config{
		MinNodes:         2,
		MaxNodes:         16,
		JoinTimeout:      40 * time.Millisecond,
		HeartbeatTimeout: time.Second,
		SweepInterval:    2 * time.Millisecond,
	}
	coord := newTestCoordinator(t, cfg)
	ctx := context.Background()
	mainIDs := []string{"fence-0", "fence-1", "fence-2", "fence-3"}

	initialHandles := make([]*rendezvous.JoinHandle, len(mainIDs))
	for i, id := range mainIDs {
		handle, err := coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id})
		if err != nil {
			t.Fatalf("initial Join %s: %v", id, err)
		}
		initialHandles[i] = handle
	}
	oldView := waitHandleView(t, initialHandles[0])
	for _, handle := range initialHandles[1:] {
		if view := waitHandleView(t, handle); view.RoundID != oldView.RoundID {
			t.Fatal("initial fence cluster split across rounds")
		}
	}
	assertDenseRanks(t, oldView)

	const cycles = 20
	const workers = 16
	const callsPerWorker = 25
	for cycle := 0; cycle < cycles; cycle++ {
		triggerID := fmt.Sprintf("trigger-%02d", cycle)
		triggerHandle, err := coord.Join(ctx, rendezvous.JoinRequest{NodeID: triggerID, SessionID: triggerID})
		if err != nil {
			t.Fatalf("trigger Join cycle %d: %v", cycle, err)
		}

		var burstWG sync.WaitGroup
		var staleHB, staleCommit, unexpected atomic.Int64
		for worker := 0; worker < workers; worker++ {
			burstWG.Add(1)
			go func(worker int) {
				defer burstWG.Done()
				for call := 0; call < callsPerWorker; call++ {
					id := mainIDs[(worker+call)%len(mainIDs)]
					hbErr := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: id, RoundID: oldView.RoundID})
					if errors.Is(hbErr, rendezvous.ErrStaleRound) {
						staleHB.Add(1)
					} else if hbErr != nil {
						unexpected.Add(1)
					}
					rank, _ := oldView.RankOf(id)
					_, commitErr := coord.CommitGradients(rendezvous.GradientCommit{
						RoundID: oldView.RoundID, NodeID: id, Rank: rank,
						Step: int64(cycle*callsPerWorker + call),
					})
					if errors.Is(commitErr, rendezvous.ErrStaleRound) {
						staleCommit.Add(1)
					} else if commitErr != nil {
						unexpected.Add(1)
					}
				}
			}(worker)
		}
		burstWG.Wait()

		wantCalls := int64(workers * callsPerWorker)
		if unexpected.Load() != 0 {
			t.Fatalf("cycle %d: %d unexpected non-fencing errors during stale burst", cycle, unexpected.Load())
		}
		if staleHB.Load() != wantCalls || staleCommit.Load() != wantCalls {
			t.Fatalf("cycle %d: fencing rejections hb=%d commit=%d, want %d each", cycle, staleHB.Load(), staleCommit.Load(), wantCalls)
		}

		nextHandles := []*rendezvous.JoinHandle{triggerHandle}
		for _, id := range mainIDs {
			handle, joinErr := coord.Join(ctx, rendezvous.JoinRequest{NodeID: id, SessionID: id + "-gen"})
			if joinErr != nil {
				t.Fatalf("rejoin %s cycle %d: %v", id, cycle, joinErr)
			}
			nextHandles = append(nextHandles, handle)
		}
		var newView *rendezvous.View
		for _, handle := range nextHandles {
			view := waitHandleView(t, handle)
			if newView == nil {
				newView = view
			} else if view.RoundID != newView.RoundID {
				t.Fatalf("cycle %d: rejoined nodes converged on different rounds", cycle)
			}
		}
		assertDenseRanks(t, newView)
		if newView.WorldSize != len(mainIDs)+1 {
			t.Fatalf("cycle %d: new size = %d, want %d", cycle, newView.WorldSize, len(mainIDs)+1)
		}

		for _, id := range mainIDs {
			if hbErr := coord.Heartbeat(rendezvous.HeartbeatRequest{NodeID: id, RoundID: newView.RoundID}); hbErr != nil {
				t.Fatalf("cycle %d: heartbeat on new round rejected: %v", cycle, hbErr)
			}
			rank, _ := newView.RankOf(id)
			if _, commitErr := coord.CommitGradients(rendezvous.GradientCommit{
				RoundID: newView.RoundID, NodeID: id, Rank: rank, Step: int64(cycle),
			}); commitErr != nil {
				t.Fatalf("cycle %d: commit on new round rejected: %v", cycle, commitErr)
			}
		}
		oldView = newView
	}

	views := coord.Views()
	if len(views) != cycles+1 {
		t.Fatalf("closed views = %d, want %d", len(views), cycles+1)
	}
	for index, view := range views {
		if view.RoundID != uint64(index+1) {
			t.Fatalf("view %d has round id %d, want %d", index, view.RoundID, index+1)
		}
		assertDenseRanks(t, view)
	}
}
