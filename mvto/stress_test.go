package mvto

import (
	"errors"
	"fmt"
	"math/rand"
	"sort"
	"sync"
	"testing"
	"time"
)

type stressToken struct {
	tx  TransactionID
	ord int
}

type stressRead struct {
	key    string
	result ReadResult
}

type stressTrace struct {
	id       TransactionID
	ts       Timestamp
	readOnly bool
	begin    time.Time
	end      time.Time

	reads  []stressRead
	writes map[string]stressToken

	failedOp   bool
	abortCause error
	status     Status
}

func TestConcurrentRandomMVTOStress(t *testing.T) {
	for seed := int64(1); seed <= 3; seed++ {
		seed := seed
		t.Run(fmt.Sprintf("seed-%d", seed), func(t *testing.T) {
			runMVTOStress(t, seed)
		})
	}
}

func runMVTOStress(t *testing.T, seed int64) {
	t.Helper()
	const (
		keyCount = 7
		workers  = 10
		txPer    = 55
	)

	db := New()
	keys := make([]string, keyCount)
	for i := range keys {
		keys[i] = fmt.Sprintf("k%d", i)
	}

	base := db.Begin()
	baseTrace := &stressTrace{
		id:     base.ID(),
		ts:     base.Timestamp(),
		begin:  time.Now(),
		writes: make(map[string]stressToken),
		status: StatusActive,
	}
	for i, key := range keys {
		token := stressToken{tx: base.ID(), ord: i}
		if err := base.Write(key, token); err != nil {
			t.Fatalf("base write: %v", err)
		}
		baseTrace.writes[key] = token
	}
	if err := base.Commit(); err != nil {
		t.Fatalf("base commit: %v", err)
	}
	baseTrace.end = time.Now()
	baseTrace.status = StatusCommitted

	var (
		mu     sync.Mutex
		traces = []*stressTrace{baseTrace}
		wg     sync.WaitGroup
	)

	start := make(chan struct{})
	for worker := 0; worker < workers; worker++ {
		worker := worker
		wg.Add(1)
		go func() {
			defer wg.Done()
			rng := rand.New(rand.NewSource(seed*1000 + int64(worker)))
			<-start
			for iter := 0; iter < txPer; iter++ {
				tr := runOneStressTx(db, keys, rng)
				mu.Lock()
				traces = append(traces, tr)
				mu.Unlock()
			}
		}()
	}

	stopGC := make(chan struct{})
	var gcWG sync.WaitGroup
	gcWG.Add(1)
	go func() {
		defer gcWG.Done()
		ticker := time.NewTicker(250 * time.Microsecond)
		defer ticker.Stop()
		for {
			select {
			case <-stopGC:
				return
			case <-ticker.C:
				db.CollectGarbage()
			}
		}
	}()

	close(start)
	wg.Wait()
	close(stopGC)
	gcWG.Wait()

	mu.Lock()
	all := append([]*stressTrace(nil), traces...)
	mu.Unlock()

	if err := checkMVTOHistory(all); err != nil {
		t.Fatalf("history is not strictly serializable: %v", err)
	}

	stats := db.Stats()
	t.Logf("seed=%d stats=%+v", seed, stats)
	if stats.Deadlocks != 0 {
		t.Fatalf("unexpected wait-graph deadlocks: %d", stats.Deadlocks)
	}
	if stats.ReadWaits == 0 {
		t.Fatalf("workload exercised no dirty-read waits: %+v", stats)
	}
	if stats.TransactionsAborted == 0 {
		t.Fatalf("workload exercised no write conflicts: %+v", stats)
	}
	if stats.TransactionsCommitted < workers {
		t.Fatalf("too few commits: %+v", stats)
	}
	if stats.Reads == 0 || stats.Writes == 0 {
		t.Fatalf("workload did not exercise both reads and writes: %+v", stats)
	}
	if stats.VersionsPruned == 0 {
		t.Fatalf("concurrent GC never pruned a safe version: %+v", stats)
	}
}

func runOneStressTx(db *DB, keys []string, rng *rand.Rand) *stressTrace {
	readOnly := rng.Intn(100) < 18
	begin := time.Now()
	var tx *Transaction
	if readOnly {
		tx = db.BeginReadOnly()
	} else {
		tx = db.Begin()
	}
	tr := &stressTrace{
		id:       tx.ID(),
		ts:       tx.Timestamp(),
		readOnly: readOnly,
		begin:    begin,
		writes:   make(map[string]stressToken),
	}

	ops := 1 + rng.Intn(4)
	for op := 0; op < ops; op++ {
		key := keys[rng.Intn(len(keys))]
		doRead := readOnly || rng.Intn(100) < 52
		if doRead {
			result, err := tx.ReadWithInfo(key)
			if err != nil {
				tr.failedOp = true
				tr.abortCause = err
				break
			}
			tr.reads = append(tr.reads, stressRead{key: key, result: result})
		} else {
			token := stressToken{tx: tx.ID(), ord: op}
			if err := tx.Write(key, token); err != nil {
				tr.failedOp = true
				tr.abortCause = err
				break
			}
			tr.writes[key] = token
			// Keep some versions pending long enough for concurrent
			// readers to exercise the dirty-read wait path.
			if rng.Intn(100) < 45 {
				time.Sleep(time.Duration(30+rng.Intn(180)) * time.Microsecond)
			}
		}
		if rng.Intn(100) < 18 {
			time.Sleep(time.Duration(rng.Intn(80)) * time.Microsecond)
		}
	}

	switch tx.Status() {
	case StatusAborted:
		// An MVTO transaction must only abort because one of its own
		// operations failed, never merely because a writer it waited on
		// aborted.
		if !tr.failedOp {
			tr.abortCause = fmt.Errorf("cascading abort without a failing operation")
		}
	case StatusActive, StatusWaiting:
		if !tr.failedOp {
			if err := tx.Commit(); err != nil {
				tr.failedOp = true
				tr.abortCause = err
			}
		} else {
			tx.Abort()
		}
	case StatusCommitted:
		tr.failedOp = true
		tr.abortCause = ErrTxDone
	}

	tr.end = time.Now()
	tr.status = tx.Status()
	if tr.status == StatusAborted && tr.abortCause == nil {
		tr.abortCause = ErrAborted
	}
	return tr
}

func checkMVTOHistory(traces []*stressTrace) error {
	committed := make(map[TransactionID]*stressTrace)
	for _, tr := range traces {
		if tr.status == StatusCommitted {
			committed[tr.id] = tr
		}
		if tr.status == StatusAborted {
			if tr.abortCause == nil {
				return fmt.Errorf("tx %d aborted without a cause", tr.id)
			}
			if tr.abortCause.Error() == "cascading abort without a failing operation" {
				return fmt.Errorf("tx %d suffered a cascading abort", tr.id)
			}
			if !errors.Is(tr.abortCause, ErrAborted) {
				return fmt.Errorf("tx %d aborted unexpectedly: %v", tr.id, tr.abortCause)
			}
		}
	}

	writersByKey := make(map[string][]*stressTrace)
	for _, tr := range committed {
		for key := range tr.writes {
			writersByKey[key] = append(writersByKey[key], tr)
		}
	}
	for key := range writersByKey {
		sort.Slice(writersByKey[key], func(i, j int) bool {
			return writersByKey[key][i].ts < writersByKey[key][j].ts
		})
	}

	edges := make(map[[2]TransactionID]struct{})
	addEdge := func(from, to TransactionID) {
		if from == to {
			return
		}
		edges[[2]TransactionID{from, to}] = struct{}{}
	}

	// Reads must name a committed source version and must not have skipped
	// a committed version whose timestamp was visible to the reader.
	for _, reader := range committed {
		for _, rd := range reader.reads {
			if rd.result.Writer == reader.id {
				continue
			}
			if !rd.result.Committed {
				return fmt.Errorf("dirty read: tx %d read tx %d's uncommitted %s", reader.id, rd.result.Writer, rd.key)
			}
			writer := committed[rd.result.Writer]
			if writer == nil {
				var found *stressTrace
				for _, candidate := range traces {
					if candidate.id == rd.result.Writer {
						found = candidate
						break
					}
				}
				return fmt.Errorf("read from non-committed tx %d (reader %d key %s result %+v trace %+v)",
					rd.result.Writer, reader.id, rd.key, rd.result, found)
			}
			if writer.ts > reader.ts {
				return fmt.Errorf("tx %d read a future version from tx %d", reader.id, writer.id)
			}

			chain := writersByKey[rd.key]
			firstAfterSource := sort.Search(len(chain), func(i int) bool {
				return chain[i].ts > writer.ts
			})
			for _, other := range chain[firstAfterSource:] {
				if other.id == reader.id {
					continue
				}
				if other.ts <= reader.ts {
					return fmt.Errorf("tx %d read %s from tx %d but skipped visible version from tx %d",
						reader.id, rd.key, writer.id, other.id)
				}
				break
			}

			addEdge(writer.id, reader.id)

			// R -> next committed writer after R's timestamp is the
			// anti-dependency that keeps R before later versions.
			next := sort.Search(len(chain), func(i int) bool {
				return chain[i].ts > reader.ts
			})
			if next < len(chain) {
				addEdge(reader.id, chain[next].id)
			}
		}
	}

	// Version-order (write-write) edges.
	for _, chain := range writersByKey {
		for i := 1; i < len(chain); i++ {
			addEdge(chain[i-1].id, chain[i].id)
		}
	}

	// Strict real-time order: a completed transaction that began after
	// another completed must have the later timestamp.
	for _, a := range committed {
		for _, b := range committed {
			if a.id == b.id {
				continue
			}
			if !a.end.Before(b.begin) {
				continue
			}
			if a.ts >= b.ts {
				return fmt.Errorf("real-time order violated: tx %d ended before tx %d began but has ts %d >= %d",
					a.id, b.id, a.ts, b.ts)
			}
		}
	}

	// Every edge should increase timestamp. This is the MVTO serial order.
	indegree := make(map[TransactionID]int)
	adj := make(map[TransactionID][]TransactionID)
	for _, tr := range committed {
		indegree[tr.id] = 0
	}
	for edge := range edges {
		from, to := edge[0], edge[1]
		ft, okFrom := committed[from]
		tt, okTo := committed[to]
		if !okFrom || !okTo {
			return fmt.Errorf("serialization edge references unknown transaction %d -> %d", from, to)
		}
		if ft.ts >= tt.ts {
			return fmt.Errorf("serialization edge %d -> %d does not follow timestamp order (%d >= %d)",
				from, to, ft.ts, tt.ts)
		}
		adj[from] = append(adj[from], to)
		indegree[to]++
	}

	queue := make([]TransactionID, 0, len(committed))
	for id, indeg := range indegree {
		if indeg == 0 {
			queue = append(queue, id)
		}
	}
	sort.Slice(queue, func(i, j int) bool { return queue[i] < queue[j] })
	processed := 0
	for len(queue) > 0 {
		id := queue[0]
		queue = queue[1:]
		processed++
		for _, next := range adj[id] {
			indegree[next]--
			if indegree[next] == 0 {
				queue = append(queue, next)
			}
		}
	}
	if processed != len(committed) {
		return fmt.Errorf("serialization graph has a cycle: processed %d of %d", processed, len(committed))
	}
	return nil
}
