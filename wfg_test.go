package wfg_test

import (
	"fmt"
	"sort"
	"strings"
	"sync"
	"testing"

	wfg "prescreen.local/ps-dfd9304b61"
)

// reportRing reports the canonical cross-shard ring
// ids[0] -> ids[1] -> ids[2] -> ids[0] using three distinct row keys.
// keys[0] is the lock held by ids[1] that ids[0] waits on, and so on.
func reportRing(t *testing.T, c *wfg.Collector, node string, ids [3]wfg.TxnID, gen uint64, keys [3]wfg.KeyDigest) {
	t.Helper()
	r := c.Reporter(wfg.NodeID(node))
	r.WaitFor(ids[0], ids[1], keys[0], gen)
	r.WaitFor(ids[1], ids[2], keys[1], gen)
	r.WaitFor(ids[2], ids[0], keys[2], gen)
}

// releaseRing unlocks the three lock incarnations backing reportRing.
func releaseRing(c *wfg.Collector, ids [3]wfg.TxnID, gen uint64, keys [3]wfg.KeyDigest) {
	c.Release(ids[1], keys[0], gen)
	c.Release(ids[2], keys[1], gen)
	c.Release(ids[0], keys[2], gen)
}

func cycleSignature(cy wfg.Cycle) string {
	parts := make([]string, len(cy.Nodes))
	for i, id := range cy.Nodes {
		parts[i] = string(id)
	}
	return strings.Join(parts, ",")
}

func TestReporterEdgesCarryLogicalTimestampsAndGeneration(t *testing.T) {
	c := wfg.NewCollector()
	node1 := c.Reporter("node-1")
	seq1 := node1.WaitFor("T1", "T2", "k-row-1", 7)
	seq2 := node1.WaitFor("T2", "T3", "k-row-2", 7)
	if seq1 != 1 || seq2 != 2 {
		t.Fatalf("node logical timestamps not monotonic: seq1=%d seq2=%d", seq1, seq2)
	}

	node2 := c.Reporter("node-2")
	if seq := node2.WaitFor("T3", "T1", "k-row-3", 3); seq != 1 {
		t.Fatalf("each replica owns an independent monotonic clock, got seq=%d", seq)
	}

	snap := c.Snapshot()
	if len(snap.Edges) != 3 {
		t.Fatalf("expected 3 aggregated edges, got %d", len(snap.Edges))
	}
	byKey := make(map[wfg.KeyDigest]wfg.Edge, len(snap.Edges))
	for _, e := range snap.Edges {
		byKey[e.Key] = e
	}
	edge := byKey["k-row-1"]
	if edge.Waiter != "T1" || edge.Holder != "T2" || edge.Key != "k-row-1" ||
		edge.Gen != 7 || edge.Seq != 1 || edge.Node != "node-1" {
		t.Fatalf("edge fields not propagated: %+v", edge)
	}

	stats := c.Stats()
	if stats.Edges != 3 || stats.Transactions != 3 {
		t.Fatalf("unexpected stats: %+v", stats)
	}

	clock := wfg.NewLogicalClock()
	if clock.Tick() != 1 || clock.Tick() != 2 {
		t.Fatal("Tick must advance monotonically from zero")
	}
	if got := clock.Observe(10); got != 11 || clock.Now() != 11 {
		t.Fatalf("Lamport Observe merge wrong: got %d now=%d", got, clock.Now())
	}
}

func TestStaleGenerationSuppressesPhantomDeadlock(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)
	ids := [3]wfg.TxnID{"T1", "T2", "T3"}
	keys := [3]wfg.KeyDigest{"k1", "k2", "k3"}

	reportRing(t, c, "shard-1", ids, 1, keys)
	rep := d.Detect()
	if !rep.HasDeadlock() || len(rep.Cycles) != 1 {
		t.Fatalf("expected one real ring, got cycles=%+v", rep.Cycles)
	}

	// The locks are released and re-acquired at generation 2.
	releaseRing(c, ids, 1, keys)
	for i := range keys {
		c.Acquire(ids[(i+1)%3], keys[i], 2)
	}

	// An asynchronous snapshot replay delivers the old gen-1 edges late.
	stale := c.Reporter("shard-1")
	stale.WaitFor(ids[0], ids[1], keys[0], 1)
	stale.WaitFor(ids[1], ids[2], keys[1], 1)
	stale.WaitFor(ids[2], ids[0], keys[2], 1)

	rep = d.Detect()
	if rep.HasDeadlock() {
		t.Fatalf("phantom deadlock from stale generation survived: %+v", rep.Cycles)
	}
	if rep.Drops.StaleGen == 0 {
		t.Fatalf("expected stale-generation eviction counters, drops=%+v", rep.Drops)
	}
	if rep.Drops.Released < 3 {
		t.Fatalf("expected unlock evictions, drops=%+v", rep.Drops)
	}
}

func TestTerminalTransactionResidualEdgesEvicted(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)
	ids := [3]wfg.TxnID{"U1", "U2", "U3"}
	keys := [3]wfg.KeyDigest{"u1", "u2", "u3"}
	reportRing(t, c, "shard-2", ids, 1, keys)

	if rep := d.Detect(); len(rep.Cycles) != 1 {
		t.Fatalf("expected ring before terminal report, got %+v", rep.Cycles)
	}

	c.Commit(ids[1])
	// A late edge whose endpoint just committed must be rejected at ingestion.
	c.WaitFor(ids[0], ids[1], keys[0], 9)

	rep := d.Detect()
	if rep.HasDeadlock() {
		t.Fatalf("committed transaction residual produced deadlock: %+v", rep.Cycles)
	}
	if rep.Drops.Terminal == 0 {
		t.Fatalf("expected terminal-edge eviction counters, drops=%+v", rep.Drops)
	}

	// Aborting another ring member likewise clears everything.
	other := [3]wfg.TxnID{"V1", "V2", "V3"}
	otherKeys := [3]wfg.KeyDigest{"v1", "v2", "v3"}
	reportRing(t, c, "shard-3", other, 1, otherKeys)
	if rep = d.Detect(); len(rep.Cycles) != 1 {
		t.Fatalf("expected second ring, got %+v", rep.Cycles)
	}
	c.Abort(other[2])
	if rep = d.Detect(); rep.HasDeadlock() {
		t.Fatalf("aborted transaction residual produced deadlock: %+v", rep.Cycles)
	}
}

func TestTarjanSCCAndElementaryCycleEnumeration(t *testing.T) {
	c := wfg.NewCollector()
	// Ring A -> B -> C -> A.
	c.WaitFor("A", "B", "kAB", 1)
	c.WaitFor("B", "C", "kBC", 1)
	c.WaitFor("C", "A", "kCA", 1)
	// Disjoint 2-cycle D <-> E.
	c.WaitFor("D", "E", "kDE1", 1)
	c.WaitFor("E", "D", "kDE2", 1)
	// DAG bridge C -> D; it must not merge the two SCCs.
	c.WaitFor("C", "D", "kCD", 1)

	d := wfg.NewDetector(c)
	rep := d.Detect()
	if len(rep.SCCs) != 2 {
		t.Fatalf("expected 2 SCCs, got %+v", rep.SCCs)
	}
	cyclicSCCs := 0
	for _, scc := range rep.SCCs {
		if scc.Cyclic {
			cyclicSCCs++
		}
	}
	if cyclicSCCs != 2 {
		t.Fatalf("expected 2 cyclic SCCs, got %+v", rep.SCCs)
	}
	if len(rep.Cycles) != 2 {
		t.Fatalf("expected 2 elementary cycles, got %+v", rep.Cycles)
	}
	signatures := map[string]bool{}
	for _, cy := range rep.Cycles {
		signatures[cycleSignature(cy)] = true
	}
	if !signatures["A,B,C"] || !signatures["D,E"] {
		t.Fatalf("unexpected cycle set: %v", signatures)
	}

	// Direct algorithm calls must be deterministic across repeated builds.
	snap := c.Snapshot()
	first := wfg.BuildGraph(snap).EnumerateCycles()
	second := wfg.BuildGraph(snap).EnumerateCycles()
	if fmt.Sprint(first) != fmt.Sprint(second) {
		t.Fatalf("cycle enumeration nondeterministic:\nfirst=%v\nsecond=%v", first, second)
	}
	scc1 := wfg.BuildGraph(snap).TarjanSCC()
	scc2 := wfg.BuildGraph(snap).TarjanSCC()
	if fmt.Sprint(scc1) != fmt.Sprint(scc2) {
		t.Fatalf("Tarjan SCC nondeterministic:\n%v\n%v", scc1, scc2)
	}
}

func TestSelfLoopCycle(t *testing.T) {
	c := wfg.NewCollector()
	c.WaitFor("X", "X", "k-self", 1)
	rep := wfg.NewDetector(c).Detect()
	if len(rep.Cycles) != 1 || len(rep.Cycles[0].Nodes) != 1 || rep.Cycles[0].Nodes[0] != "X" {
		t.Fatalf("self-loop not enumerated correctly: %+v", rep.Cycles)
	}
	if len(rep.Victims) != 1 || rep.Victims[0].ID != "X" {
		t.Fatalf("self-loop victim wrong: %+v", rep.Victims)
	}
}

func TestSingleRingVictimDeterministicPolicy(t *testing.T) {
	cases := []struct {
		name string
		meta map[wfg.TxnID]wfg.TxnInfo
		want wfg.TxnID
	}{
		{
			name: "fewest modified rows dominates",
			meta: map[wfg.TxnID]wfg.TxnInfo{
				"T1": {ID: "T1", ModifiedRows: 9, StartSeq: 1},
				"T2": {ID: "T2", ModifiedRows: 0, StartSeq: 1},
				"T3": {ID: "T3", ModifiedRows: 4, StartSeq: 5},
			},
			want: "T2",
		},
		{
			name: "latest start wins when rows tie",
			meta: map[wfg.TxnID]wfg.TxnInfo{
				"T1": {ID: "T1", ModifiedRows: 0, StartSeq: 1},
				"T2": {ID: "T2", ModifiedRows: 0, StartSeq: 3},
				"T3": {ID: "T3", ModifiedRows: 0, StartSeq: 9},
			},
			want: "T3",
		},
		{
			name: "non critical lock wins when rows and start tie",
			meta: map[wfg.TxnID]wfg.TxnInfo{
				"T1": {ID: "T1", ModifiedRows: 0, StartSeq: 5, CriticalLock: true},
				"T2": {ID: "T2", ModifiedRows: 0, StartSeq: 5, CriticalLock: false},
				"T3": {ID: "T3", ModifiedRows: 0, StartSeq: 5, CriticalLock: true},
			},
			want: "T2",
		},
		{
			name: "lexicographic id is final tie break",
			meta: map[wfg.TxnID]wfg.TxnInfo{
				"T1": {ID: "T1"},
				"T2": {ID: "T2"},
				"T3": {ID: "T3"},
			},
			want: "T1",
		},
		{
			name: "critical flag is tertiary after rows and start",
			meta: map[wfg.TxnID]wfg.TxnInfo{
				"T1": {ID: "T1", ModifiedRows: 0, StartSeq: 100, CriticalLock: true},
				"T2": {ID: "T2", ModifiedRows: 2, StartSeq: 1, CriticalLock: false},
			},
			want: "T1",
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			c := wfg.NewCollector()
			d := wfg.NewDetector(c)
			for _, info := range tc.meta {
				c.RegisterTxn(info)
			}
			ids := [3]wfg.TxnID{"T1", "T2", "T3"}
			keys := [3]wfg.KeyDigest{"k1", "k2", "k3"}
			// The last table case only defines two transactions; build a
			// three-node ring anyway with an unregistered T3 default.
			reportRing(t, c, "node", ids, 1, keys)

			rep := d.Detect()
			if len(rep.Cycles) != 1 {
				t.Fatalf("expected one cycle, got %+v", rep.Cycles)
			}
			if len(rep.Victims) != 1 {
				t.Fatalf("expected exactly one victim for a single ring, got %+v", rep.Victims)
			}
			if rep.Victims[0].ID != tc.want {
				t.Fatalf("victim=%s want=%s rank=%+v", rep.Victims[0].ID, tc.want, rep.Victims[0].Rank)
			}
			if len(rep.Victims[0].Covers) != 1 || rep.Victims[0].Covers[0] != 0 {
				t.Fatalf("victim should cover exactly cycle 0, got %v", rep.Victims[0].Covers)
			}

			// The selected victim must actually break the ring when aborted.
			wfg.AbortVictims(c, rep.Victims)
			if rep2 := d.Detect(); rep2.HasDeadlock() {
				t.Fatalf("ring survived aborting %s: %+v", tc.want, rep2.Cycles)
			}
		})
	}
}

func TestDualRingCrossingSharedNodeSelectsOneVictim(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)

	const shared wfg.TxnID = "S"
	const a, b, cc, dd wfg.TxnID = "A", "B", "C", "D"

	// The shared articulation node is deliberately the most expensive
	// candidate (most modified rows, earliest start, critical bottleneck).
	c.RegisterTxn(wfg.TxnInfo{ID: shared, ModifiedRows: 99, StartSeq: 1, CriticalLock: true})
	for _, id := range []wfg.TxnID{a, b, cc, dd} {
		c.RegisterTxn(wfg.TxnInfo{ID: id, ModifiedRows: 1, StartSeq: 10})
	}

	// Ring 1: A -> S -> B -> A.
	c.WaitFor(a, shared, "kAS", 1)
	c.WaitFor(shared, b, "kSB", 1)
	c.WaitFor(b, a, "kBA", 1)
	// Ring 2: S -> C -> D -> S.
	c.WaitFor(shared, cc, "kSC", 1)
	c.WaitFor(cc, dd, "kCD", 1)
	c.WaitFor(dd, shared, "kDS", 1)

	rep := d.Detect()
	if len(rep.Cycles) != 2 {
		t.Fatalf("expected exactly 2 elementary cycles, got %d: %+v", len(rep.Cycles), rep.Cycles)
	}
	for i, cy := range rep.Cycles {
		if !cy.Contains(shared) {
			t.Fatalf("cycle %d %v does not contain shared node S", i, cy.Nodes)
		}
	}
	if len(rep.SCCs) != 1 || !rep.SCCs[0].Cyclic {
		t.Fatalf("expected one cyclic SCC joining both rings, got %+v", rep.SCCs)
	}

	// Minimum cover cardinality is one because S is the common vertex; the
	// costly attributes of S must not cause two separate cheap kills.
	if len(rep.Victims) != 1 {
		t.Fatalf("expected exactly one shared victim, got %+v", rep.Victims)
	}
	victim := rep.Victims[0]
	if victim.ID != shared {
		t.Fatalf("expected shared node S as sole victim, got %s (rank=%+v)", victim.ID, victim.Rank)
	}
	if len(victim.Covers) != 2 {
		t.Fatalf("shared victim should cover both cycles, got covers=%v", victim.Covers)
	}

	// Arbitration over the same immutable snapshot is deterministic.
	for i := 0; i < 100; i++ {
		again := wfg.ResolveVictims(rep.Cycles, rep.Txns)
		if len(again) != 1 || again[0].ID != shared {
			t.Fatalf("resolution nondeterministic on iteration %d: %+v", i, again)
		}
	}

	// One abort of S must destroy both overlapping rings at once.
	wfg.AbortVictims(c, rep.Victims)
	rep2 := d.Detect()
	if len(rep2.Cycles) != 0 {
		t.Fatalf("both rings should be broken by aborting S, remaining cycles=%+v", rep2.Cycles)
	}
}

func TestOverlappingRingsSharingEdgePickOneSharedVictim(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)
	// C1: A -> B -> C -> A ; C2: A -> B -> D -> A (shared directed edge A->B
	// and shared vertices A,B).
	c.WaitFor("A", "B", "kAB", 1)
	c.WaitFor("B", "C", "kBC", 1)
	c.WaitFor("C", "A", "kCA", 1)
	c.WaitFor("B", "D", "kBD", 1)
	c.WaitFor("D", "A", "kDA", 1)

	rep := d.Detect()
	if len(rep.Cycles) != 2 {
		t.Fatalf("expected 2 cycles, got %+v", rep.Cycles)
	}
	if len(rep.Victims) != 1 {
		t.Fatalf("two cycles sharing A/B must need only one victim, got %+v", rep.Victims)
	}
	if rep.Victims[0].ID != "A" && rep.Victims[0].ID != "B" {
		t.Fatalf("shared-edge victim must be A or B, got %s", rep.Victims[0].ID)
	}
	wfg.AbortVictims(c, rep.Victims)
	if rep2 := d.Detect(); rep2.HasDeadlock() {
		t.Fatalf("overlapping rings survived: %+v", rep2.Cycles)
	}
}

func TestDisjointRingsPickOneVictimPerRing(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)
	ring1 := [3]wfg.TxnID{"R1A", "R1B", "R1C"}
	key1 := [3]wfg.KeyDigest{"r1-k0", "r1-k1", "r1-k2"}
	ring2 := [3]wfg.TxnID{"R2A", "R2B", "R2C"}
	key2 := [3]wfg.KeyDigest{"r2-k0", "r2-k1", "r2-k2"}

	c.RegisterTxn(wfg.TxnInfo{ID: ring1[1], ModifiedRows: 0, StartSeq: 5})
	c.RegisterTxn(wfg.TxnInfo{ID: ring1[0], ModifiedRows: 4, StartSeq: 1})
	c.RegisterTxn(wfg.TxnInfo{ID: ring1[2], ModifiedRows: 2, StartSeq: 2})
	c.RegisterTxn(wfg.TxnInfo{ID: ring2[1], ModifiedRows: 0, StartSeq: 5})
	c.RegisterTxn(wfg.TxnInfo{ID: ring2[0], ModifiedRows: 4, StartSeq: 1})
	c.RegisterTxn(wfg.TxnInfo{ID: ring2[2], ModifiedRows: 2, StartSeq: 2})

	reportRing(t, c, "n1", ring1, 1, key1)
	reportRing(t, c, "n2", ring2, 1, key2)

	rep := d.Detect()
	if len(rep.Cycles) != 2 {
		t.Fatalf("expected two disjoint cycles, got %+v", rep.Cycles)
	}
	if len(rep.Victims) != 2 {
		t.Fatalf("disjoint rings require one victim each, got %+v", rep.Victims)
	}
	ids := rep.VictimIDs()
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	if ids[0] != ring1[1] || ids[1] != ring2[1] {
		t.Fatalf("expected cheapest per-ring victims [%s %s], got %v", ring1[1], ring2[1], ids)
	}

	wfg.AbortVictims(c, rep.Victims)
	if rep2 := d.Detect(); rep2.HasDeadlock() {
		t.Fatalf("disjoint rings survived victim aborts: %+v", rep2.Cycles)
	}
}

func TestMinimumCoverSetForDenseOverlappingCycles(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)
	// Bidirectional triangle P <-> Q <-> R <-> P. It contains five elementary
	// cycles: three 2-cycles and two directed 3-cycles. No single vertex hits
	// all cycles, so the minimum cover cardinality is exactly two; with equal
	// costs the deterministic tie break selects P and Q.
	pairs := [][2]wfg.TxnID{
		{"P", "Q"}, {"Q", "P"},
		{"Q", "R"}, {"R", "Q"},
		{"R", "P"}, {"P", "R"},
	}
	for i, p := range pairs {
		c.WaitFor(p[0], p[1], wfg.KeyDigest(fmt.Sprintf("k-%d", i)), 1)
	}

	rep := d.Detect()
	if len(rep.Cycles) != 5 {
		t.Fatalf("expected 5 elementary cycles in bidirectional triangle, got %d: %+v", len(rep.Cycles), rep.Cycles)
	}
	if len(rep.Victims) != 2 {
		t.Fatalf("expected minimum cover of size 2, got %+v", rep.Victims)
	}
	ids := rep.VictimIDs()
	if ids[0] != "P" || ids[1] != "Q" {
		t.Fatalf("expected deterministic cheapest minimum cover [P Q], got %v", ids)
	}

	wfg.AbortVictims(c, rep.Victims)
	if rep2 := d.Detect(); len(rep2.Cycles) != 0 {
		t.Fatalf("minimum cover did not eliminate all cycles: %+v", rep2.Cycles)
	}
}

// TestConcurrentUnlockVersusAsyncSnapshot hammers the collector with ring
// reports and lock releases from many replica goroutines while detector
// goroutines take asynchronous snapshots. Run under `go test -race`; it
// verifies locking, linearizable eviction and absence of data races.
func TestConcurrentUnlockVersusAsyncSnapshot(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)

	const workers = 8
	const iterations = 60
	const readers = 4

	var readerWG sync.WaitGroup
	stopReaders := make(chan struct{})
	for r := 0; r < readers; r++ {
		readerWG.Add(1)
		go func() {
			defer readerWG.Done()
			for {
				select {
				case <-stopReaders:
					return
				default:
				}
				rep := d.Detect()
				// The arbitration output must always be internally consistent.
				for _, victim := range rep.Victims {
					if len(victim.Covers) == 0 {
						t.Errorf("victim %s covers no cycle", victim.ID)
					}
				}
				_ = c.Stats()
			}
		}()
	}

	var writerWG sync.WaitGroup
	for w := 0; w < workers; w++ {
		writerWG.Add(1)
		go func(worker int) {
			defer writerWG.Done()
			node := c.Reporter(wfg.NodeID(fmt.Sprintf("node-%d", worker)))
			ids := [3]wfg.TxnID{
				wfg.TxnID(fmt.Sprintf("w%d-T1", worker)),
				wfg.TxnID(fmt.Sprintf("w%d-T2", worker)),
				wfg.TxnID(fmt.Sprintf("w%d-T3", worker)),
			}
			keys := [3]wfg.KeyDigest{
				wfg.KeyDigest(fmt.Sprintf("w%d-k0", worker)),
				wfg.KeyDigest(fmt.Sprintf("w%d-k1", worker)),
				wfg.KeyDigest(fmt.Sprintf("w%d-k2", worker)),
			}
			c.RegisterTxn(wfg.TxnInfo{ID: ids[0], StartSeq: 1, ModifiedRows: worker % 3})
			c.RegisterTxn(wfg.TxnInfo{ID: ids[1], StartSeq: 2, ModifiedRows: (worker + 1) % 3})
			c.RegisterTxn(wfg.TxnInfo{ID: ids[2], StartSeq: 3, ModifiedRows: (worker + 2) % 3})

			for i := uint64(1); i <= iterations; i++ {
				reportRing(t, c, fmt.Sprintf("node-%d", worker), ids, i, keys)
				// Concurrent unlock race: tear down the whole generation.
				releaseRing(c, ids, i, keys)
				// A next-generation wave reported and released immediately,
				// exercising generation advancement and stale suppression.
				node.WaitFor(ids[0], ids[1], keys[0], i+1)
				c.Release(ids[1], keys[0], i+1)
			}
		}(w)
	}

	writerWG.Wait()
	close(stopReaders)
	readerWG.Wait()

	// Quiescent state: every reported incarnation was released, so no edge or
	// cycle may remain. This is the deterministic outcome the race exposes.
	rep := d.Detect()
	if len(rep.Edges) != 0 {
		t.Fatalf("expected all edges released after quiescence, got %d edges: %+v", len(rep.Edges), rep.Edges)
	}
	if len(rep.Cycles) != 0 {
		t.Fatalf("expected no cycles after unlock storm, got %+v", rep.Cycles)
	}
	if rep.Drops.Released < workers*iterations {
		t.Fatalf("expected many release evictions, got drops=%+v", rep.Drops)
	}
}

func TestConcurrentTerminalReportsAndSnapshot(t *testing.T) {
	c := wfg.NewCollector()
	d := wfg.NewDetector(c)

	var wg sync.WaitGroup
	for w := 0; w < 6; w++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			ids := [3]wfg.TxnID{
				wfg.TxnID(fmt.Sprintf("c%d-a", worker)),
				wfg.TxnID(fmt.Sprintf("c%d-b", worker)),
				wfg.TxnID(fmt.Sprintf("c%d-c", worker)),
			}
			keys := [3]wfg.KeyDigest{
				wfg.KeyDigest(fmt.Sprintf("c%d-k0", worker)),
				wfg.KeyDigest(fmt.Sprintf("c%d-k1", worker)),
				wfg.KeyDigest(fmt.Sprintf("c%d-k2", worker)),
			}
			for i := uint64(1); i <= 30; i++ {
				reportRing(t, c, fmt.Sprintf("cnode-%d", worker), ids, i, keys)
				if i%3 == 0 {
					c.Abort(ids[i%3])
					return
				}
				releaseRing(c, ids, i, keys)
			}
		}(w)
	}

	stop := make(chan struct{})
	var readers sync.WaitGroup
	readers.Add(1)
	go func() {
		defer readers.Done()
		for {
			select {
			case <-stop:
				return
			default:
				_ = d.Detect()
			}
		}
	}()

	wg.Wait()
	close(stop)
	readers.Wait()

	rep := d.Detect()
	if rep.HasDeadlock() {
		t.Fatalf("terminal churn left deadlock: %+v", rep.Cycles)
	}
}

func TestCollectorConvenienceAPIAndCompactBranches(t *testing.T) {
	c := wfg.NewCollector()
	if clock := c.Clock(); clock == nil || clock.Tick() != 1 {
		t.Fatal("collector clock accessor wrong")
	}
	if reporter := c.Reporter("node"); reporter.Clock() == nil {
		t.Fatal("reporter clock accessor wrong")
	}

	c.BeginTxn("Z1", 1, 2)
	c.AddModifiedRows("Z1", 3)
	c.MarkCriticalLock("Z1", true)
	snap := c.Snapshot()
	info := snap.Txns["Z1"]
	if info.ModifiedRows != 5 || !info.CriticalLock || info.State != wfg.TxnActive || info.StartSeq != 1 {
		t.Fatalf("transaction metadata helpers wrong: %+v", info)
	}

	c.WaitFor("G1", "G2", "gk", 1)
	snap = c.Snapshot()
	graph := wfg.BuildGraph(snap)
	if !graph.HasEdge("G1", "G2") {
		t.Fatal("HasEdge should find G1 -> G2")
	}
	if outgoing := graph.Outgoing("G1"); len(outgoing) != 1 || outgoing[0] != "G2" {
		t.Fatalf("Outgoing wrong: %v", outgoing)
	}
	if idx, ok := graph.NodeIndex("G2"); !ok || idx < 0 {
		t.Fatalf("NodeIndex wrong: %d ok=%v", idx, ok)
	}
	if edges := graph.EdgesBetween("G1", "G2"); len(edges) != 1 || edges[0].Gen != 1 {
		t.Fatalf("EdgesBetween wrong: %+v", edges)
	}
	if cycles := graph.EnumerateCycles(); len(cycles) != 0 {
		t.Fatalf("a single directed edge must not form a cycle, got %+v", cycles)
	}

	// Compact stale-generation branch: edge at gen 1 while the key advanced to gen 2.
	c.Acquire("G2", "gk", 2)
	drops := c.Compact()
	if drops.StaleGen == 0 {
		t.Fatalf("Compact should evict the stale-generation edge, drops=%+v", drops)
	}
	if stats := c.Stats(); stats.Edges != 0 {
		t.Fatalf("expected no edges after stale compaction, got %d", stats.Edges)
	}

	// Compact terminal branch driven by metadata-only terminal registration.
	c.WaitFor("H1", "H2", "hk", 1)
	c.RegisterTxn(wfg.TxnInfo{ID: "H2", State: wfg.TxnCommitted})
	drops = c.Compact()
	if drops.Terminal == 0 {
		t.Fatalf("Compact should purge terminal-transaction residual, drops=%+v", drops)
	}
	if stats := c.Stats(); stats.Edges != 0 {
		t.Fatalf("expected no edges after terminal compaction, got %d", stats.Edges)
	}

	// Cycle.Len on a known 2-cycle.
	ring := wfg.NewCollector()
	ring.WaitFor("L1", "L2", "lk1", 1)
	ring.WaitFor("L2", "L1", "lk2", 1)
	rep := wfg.NewDetector(ring).Detect()
	if len(rep.Cycles) != 1 || rep.Cycles[0].Len() != 2 {
		t.Fatalf("expected one 2-vertex cycle, got %+v", rep.Cycles)
	}
}
