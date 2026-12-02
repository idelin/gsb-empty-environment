package mvcc

import (
	"errors"
	"strconv"
	"testing"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
)

type testHarness struct {
	cluster   *Cluster
	shards    map[NodeID]*Shard
	clocks    map[NodeID]*hlc.Clock
	manuals   map[NodeID]*hlc.Manual
	maxOffset time.Duration
}

func newHarness(t *testing.T) *testHarness {
	t.Helper()
	maxOffset := 100 * time.Millisecond
	base := time.Unix(1_000_000, 0)

	h := &testHarness{
		shards:    map[NodeID]*Shard{},
		clocks:    map[NodeID]*hlc.Clock{},
		manuals:   map[NodeID]*hlc.Manual{},
		maxOffset: maxOffset,
	}
	nodes := []struct {
		id   NodeID
		skew time.Duration
	}{
		{"n1", 0},
		{"n2", 10 * time.Millisecond},
		{"n3", 20 * time.Millisecond},
	}
	var shards []*Shard
	for _, n := range nodes {
		manual := hlc.NewManual(base.Add(n.skew))
		clock := hlc.NewClock(manual.Now, maxOffset)
		shard := NewShard(n.id, clock, maxOffset)
		h.manuals[n.id] = manual
		h.clocks[n.id] = clock
		h.shards[n.id] = shard
		shards = append(shards, shard)
	}
	h.cluster = NewCluster(shards)
	return h
}

func (h *testHarness) shardOf(key string) *Shard {
	return h.cluster.route(key)
}

// keyRoutedTo returns a key that the cluster routes to the given node, which
// lets deterministic tests target a specific node despite hash-based routing.
func (h *testHarness) keyRoutedTo(node NodeID, prefix string) string {
	for i := 0; ; i++ {
		key := prefix + "-" + strconv.Itoa(i)
		if h.cluster.route(key).id == node {
			return key
		}
	}
}

func (h *testHarness) runner(node NodeID, priority int) *Runner {
	return NewRunner(h.cluster, h.clocks[node], priority)
}

// seedObserved captures an observed timestamp on node at its current HLC time.
func (h *testHarness) seedObserved(txn *Txn, node NodeID) hlc.Timestamp {
	ts := h.clocks[node].Last()
	txn.SeedObserved(node, ts)
	return ts
}

func TestUncertaintyIntervalErrorCarriesConflictTS(t *testing.T) {
	h := newHarness(t)
	key := "order-42"
	target := h.shardOf(key)

	reader := h.runner("n1", 1)
	txn := reader.newAttempt(nil)

	// First contact happens before the conflicting write exists.
	observedAt := h.seedObserved(txn, target.id)

	// The node's clock advances and a write lands inside the uncertainty
	// window of the still-open read transaction.
	h.manuals[target.id].Advance(25 * time.Millisecond)
	writer := h.runner(target.id, 1)
	if err := writer.RunInTxn(func(w *Txn) error {
		return w.Put(key, []byte("v-conflict"))
	}); err != nil {
		t.Fatalf("write failed: %v", err)
	}

	_, err := txn.Get(key)
	var uerr *ReadWithinUncertaintyIntervalError
	if !errors.As(err, &uerr) {
		t.Fatalf("expected ReadWithinUncertaintyIntervalError, got %v", err)
	}
	if uerr.NodeID != target.id || uerr.Key != key {
		t.Fatalf("unexpected error location: %+v", uerr)
	}
	if !uerr.ConflictTS.After(uerr.ReadTS) || uerr.ConflictTS.After(uerr.MaxTS) {
		t.Fatalf("conflict %s outside window (%s, %s]", uerr.ConflictTS, uerr.ReadTS, uerr.MaxTS)
	}
	if !uerr.ConflictTS.After(observedAt) {
		t.Fatalf("conflict must postdate the observed timestamp %s", observedAt)
	}
}

func TestRunnerRestartsWithAdvancedReadTimestamp(t *testing.T) {
	h := newHarness(t)
	key := "order-99"
	target := h.shardOf(key)

	reader := h.runner("n1", 1)

	h.manuals[target.id].Advance(20 * time.Millisecond)
	writer := h.runner(target.id, 1)
	if err := writer.RunInTxn(func(w *Txn) error {
		return w.Put(key, []byte("v1"))
	}); err != nil {
		t.Fatalf("write failed: %v", err)
	}

	var got []byte
	if err := reader.RunInTxn(func(r *Txn) error {
		v, err := r.Get(key)
		if err != nil {
			return err
		}
		got = v
		return nil
	}); err != nil {
		t.Fatalf("read transaction failed: %v", err)
	}
	if string(got) != "v1" {
		t.Fatalf("restarted read must see the conflicting value, got %q", got)
	}
	if reader.Epoch() < 2 {
		t.Fatalf("expected at least one restart, epoch=%d", reader.Epoch())
	}
}
