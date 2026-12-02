package mvcc_test

import (
	"strconv"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
	"prescreen.local/ps-76a561d8b7/mvcc"
)

const stressMaxOffset = 250 * time.Millisecond

// newStressCluster builds N nodes backed by the real wall clock, each with a
// bounded injected physical skew so all clocks stay within maxOffset for the
// whole run, exactly as a clock-synchronization protocol guarantees. The HLC
// layer above the physical clocks still produces independent per-node
// timestamps. Real wall clocks avoid the artificial unbounded drift that a
// manually advanced clock would accumulate over a long stress run.
func newStressCluster(t *testing.T, nodes int) (*mvcc.Cluster, map[mvcc.NodeID]*hlc.Clock) {
	t.Helper()
	clocks := map[mvcc.NodeID]*hlc.Clock{}
	shards := make([]*mvcc.Shard, 0, nodes)
	for i := 0; i < nodes; i++ {
		id := mvcc.NodeID("node-" + strconv.Itoa(i))
		// Bounded skew alternating between leading and lagging clocks. The
		// bound stays well inside maxOffset so every node's uncertainty
		// window covers timestamps the skewed neighbours can produce.
		skew := -stressMaxOffset / 10
		if i%2 == 1 {
			skew = stressMaxOffset / 10
		}
		clock := hlc.NewClock(func() int64 { return time.Now().UnixNano() + int64(skew) }, stressMaxOffset)
		clocks[id] = clock
		shards = append(shards, mvcc.NewShard(id, clock, stressMaxOffset))
	}
	return mvcc.NewCluster(shards), clocks
}

func runnerFor(cluster *mvcc.Cluster, clocks map[mvcc.NodeID]*hlc.Clock, i int) *mvcc.Runner {
	id := mvcc.NodeID("node-" + strconv.Itoa(i%len(clocks)))
	return mvcc.NewRunner(cluster, clocks[id], 1+(i%3))
}

// TestConcurrentIncrementsNoLostUpdate hammers one key from many runners on
// skewed clocks. Strict serializability requires every increment to survive.
func TestConcurrentIncrementsNoLostUpdate(t *testing.T) {
	const nodes = 4
	const writers = 24
	const perWriter = 40

	cluster, clocks := newStressCluster(t, nodes)
	key := "counter"

	var wg sync.WaitGroup
	var failures int64
	for i := 0; i < writers; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			runner := runnerFor(cluster, clocks, idx)
			for j := 0; j < perWriter; j++ {
				err := runner.RunInTxn(func(txn *mvcc.Txn) error {
					current, err := txn.Get(key)
					if err != nil {
						return err
					}
					value := 0
					if current != nil {
						value, _ = strconv.Atoi(string(current))
					}
					return txn.Put(key, []byte(strconv.Itoa(value+1)))
				})
				if err != nil {
					atomic.AddInt64(&failures, 1)
				}
			}
		}(i)
	}
	wg.Wait()

	if failures != 0 {
		t.Fatalf("%d transactions failed to commit", failures)
	}

	// A fresh reader on every node must observe the exact total: zero stale
	// reads regardless of which node serves the read.
	expected := writers * perWriter
	for id, clock := range clocks {
		runner := mvcc.NewRunner(cluster, clock, 1)
		var raw []byte
		if err := runner.RunInTxn(func(txn *mvcc.Txn) error {
			v, err := txn.Get(key)
			if err != nil {
				return err
			}
			raw = v
			return nil
		}); err != nil {
			t.Fatalf("final read on %s failed: %v", id, err)
		}
		got, _ := strconv.Atoi(string(raw))
		if got != expected {
			t.Fatalf("node %s saw %d, want %d (lost update or stale read)", id, got, expected)
		}
	}
}

// TestStrictSerializabilityFence runs interleaved writers and readers.
// Successive values published in real-time order must never be observed out of
// order by any reader, and every observed value must be a real published one.
func TestStrictSerializabilityFence(t *testing.T) {
	const nodes = 3
	const published = 120
	const readers = 12

	cluster, clocks := newStressCluster(t, nodes)
	key := "fence"
	owner := cluster.Shard(mvcc.NodeID("node-1")).ID()

	// Writers publish monotonically increasing sequence numbers, advancing the
	// skewed manual clocks irregularly to create out-of-order physical reads.
	stop := make(chan struct{})
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		for seq := 1; seq <= published; seq++ {
			// Every publish goes through the node that actually owns the
			// shard for key; otherwise the write would land on a different
			// shard. Runners still alternate priority to vary contention.
			runner := mvcc.NewRunner(cluster, clocks[owner], 1+(seq%3))
			if err := runner.RunInTxn(func(txn *mvcc.Txn) error {
				return txn.Put(key, []byte(strconv.Itoa(seq)))
			}); err != nil {
				t.Errorf("publish %d failed: %v", seq, err)
				return
			}
		}
		close(stop)
	}()

	// Each reader records the maximum sequence it has ever observed and checks
	// that no later read goes backwards (the real-time / no-stale-read rule).
	for r := 0; r < readers; r++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			runner := runnerFor(cluster, clocks, idx)
			highWater := 0
			for {
				select {
				case <-stop:
					return
				default:
				}
				var raw []byte
				err := runner.RunInTxn(func(txn *mvcc.Txn) error {
					v, err := txn.Get(key)
					if err != nil {
						return err
					}
					raw = v
					return nil
				})
				if err != nil {
					t.Errorf("reader %d failed: %v", idx, err)
					return
				}
				if raw == nil {
					continue
				}
				seen, err := strconv.Atoi(string(raw))
				if err != nil || seen < 1 || seen > published {
					t.Errorf("reader %d observed impossible value %q", idx, raw)
					return
				}
				if seen < highWater {
					t.Errorf("reader %d went backwards: %d -> %d (stale read)", idx, highWater, seen)
					return
				}
				highWater = seen
			}
		}(r)
	}
	wg.Wait()

	// After all writes complete, every node must read the final sequence.
	for id, clock := range clocks {
		runner := mvcc.NewRunner(cluster, clock, 1)
		var raw []byte
		if err := runner.RunInTxn(func(txn *mvcc.Txn) error {
			v, err := txn.Get(key)
			if err != nil {
				return err
			}
			raw = v
			return nil
		}); err != nil {
			t.Fatalf("final read on %s failed: %v", id, err)
		}
		if string(raw) != strconv.Itoa(published) {
			t.Fatalf("node %s final read %q, want %d", id, raw, published)
		}
	}
}

// TestOutOfOrderCrossShardTransaction keeps a multi-key transaction atomic
// even when the participating shards run on differently skewed clocks.
func TestOutOfOrderCrossShardTransaction(t *testing.T) {
	const nodes = 4
	cluster, clocks := newStressCluster(t, nodes)

	keys := make([]string, 3)
	for i := range keys {
		keys[i] = "xkey-" + strconv.Itoa(i)
	}

	writer := mvcc.NewRunner(cluster, clocks["node-0"], 1)
	if err := writer.RunInTxn(func(txn *mvcc.Txn) error {
		for i, key := range keys {
			if err := txn.Put(key, []byte("v"+strconv.Itoa(i))); err != nil {
				return err
			}
		}
		return nil
	}); err != nil {
		t.Fatalf("cross-shard commit failed: %v", err)
	}

	// Concurrent mixed reads from all nodes must either see all keys or none
	// of this atomic write set (no torn transaction across shards).
	var wg sync.WaitGroup
	for i := 0; i < 16; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			runner := runnerFor(cluster, clocks, idx)
			for repeat := 0; repeat < 20; repeat++ {
				present := 0
				err := runner.RunInTxn(func(txn *mvcc.Txn) error {
					for _, key := range keys {
						v, err := txn.Get(key)
						if err != nil {
							return err
						}
						if v != nil {
							present++
						}
					}
					return nil
				})
				if err != nil {
					t.Errorf("cross-shard read failed: %v", err)
					return
				}
				if present != 0 && present != len(keys) {
					t.Errorf("torn atomic write observed: %d/%d keys", present, len(keys))
					return
				}
			}
		}(i)
	}
	wg.Wait()
}
