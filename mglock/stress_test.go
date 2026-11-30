package mglock

import (
	"errors"
	"fmt"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

const (
	stressTables = 4
	stressPages  = 2
	stressRows   = 4
)

type stressHarness struct {
	mgr    *Manager
	db     Resource
	tables []Resource
	pages  [stressTables][stressPages]Resource
	rows   [stressTables][stressPages][stressRows]Resource

	// Per-row mock database values, guarded by the manager's row X locks.
	values [stressTables][stressPages][stressRows]int64

	mu        sync.Mutex
	committed []uint64
	wounded   []uint64
}

func newStressHarness(t *testing.T) *stressHarness {
	t.Helper()
	h := &stressHarness{mgr: NewManager()}
	h.db = Resource{Level: Database, Name: "db"}
	for ti := 0; ti < stressTables; ti++ {
		h.tables = append(h.tables, Resource{
			Level: Table, Name: fmt.Sprintf("db/t%d", ti), Parent: "db",
		})
		for pi := 0; pi < stressPages; pi++ {
			h.pages[ti][pi] = Resource{
				Level:  Page,
				Name:   fmt.Sprintf("db/t%d/p%d", ti, pi),
				Parent: fmt.Sprintf("db/t%d", ti),
			}
			for ri := 0; ri < stressRows; ri++ {
				h.rows[ti][pi][ri] = Resource{
					Level:  Row,
					Name:   fmt.Sprintf("db/t%d/p%d/r%d", ti, pi, ri),
					Parent: fmt.Sprintf("db/t%d/p%d", ti, pi),
				}
			}
		}
	}
	// Touch every node once so hierarchy validation paths are exercised.
	seed := h.mgr.Begin()
	if err := h.mgr.Acquire(seed, h.db, IX); err != nil {
		t.Fatal(err)
	}
	for ti := range h.tables {
		if err := h.mgr.Acquire(seed, h.tables[ti], IX); err != nil {
			t.Fatal(err)
		}
		for pi := 0; pi < stressPages; pi++ {
			if err := h.mgr.Acquire(seed, h.pages[ti][pi], IX); err != nil {
				t.Fatal(err)
			}
		}
	}
	if err := h.mgr.Rollback(seed); err != nil {
		t.Fatal(err)
	}
	return h
}

// lockChain acquires the database/table/page intention locks needed before a
// row-level request, honoring the hierarchy rules.
func (h *stressHarness) lockChain(txn *Transaction, ti, pi int, write bool) error {
	intention := IS
	if write {
		intention = IX
	}
	for _, res := range []Resource{h.db, h.tables[ti], h.pages[ti][pi]} {
		if mode, ok := txn.HeldMode(res.Name); ok {
			if intentionSatisfied(mode, intention) {
				continue
			}
			if err := h.mgr.Upgrade(txn, res, intention); err != nil {
				return err
			}
			continue
		}
		if err := h.mgr.Acquire(txn, res, intention); err != nil {
			return err
		}
	}
	return nil
}

func (h *stressHarness) recordOutcome(txn *Transaction, wounded bool) {
	h.mu.Lock()
	defer h.mu.Unlock()
	if wounded {
		h.wounded = append(h.wounded, txn.TS())
	} else {
		h.committed = append(h.committed, txn.TS())
	}
}

// runWorker executes a sequence of short transactions mixing reads, writes and
// S->X upgrades until the stop channel closes.
func (h *stressHarness) runWorker(stop <-chan struct{}, rngSeed int, counters *[4]int64) {
	seed := rngSeed
	randn := func(n int) int {
		// xorshift LCG, zero external dependency and race-free per worker.
		seed ^= seed << 13
		seed ^= seed >> 17
		seed ^= seed << 5
		if seed < 0 {
			seed = -seed
		}
		return seed % n
	}
	for {
		select {
		case <-stop:
			return
		default:
		}
		txn := h.mgr.Begin()
		ti, pi, ri := randn(stressTables), randn(stressPages), randn(stressRows)
		write := randn(2) == 0
		upgrade := randn(3) == 0

		var err error
		if write {
			err = h.lockChain(txn, ti, pi, true)
			if err == nil {
				err = h.mgr.Acquire(txn, h.rows[ti][pi][ri], X)
			}
			if err == nil {
				atomic.AddInt64(&h.values[ti][pi][ri], 1)
				atomic.AddInt64(&counters[0], 1)
			}
		} else {
			err = h.lockChain(txn, ti, pi, false)
			if err == nil {
				err = h.mgr.Acquire(txn, h.rows[ti][pi][ri], S)
			}
			if err == nil && upgrade {
				// Read-then-upgrade: strengthen S to X and perform a write.
				err = h.chainToIX(txn, ti, pi)
				if err == nil {
					err = h.mgr.Upgrade(txn, h.rows[ti][pi][ri], X)
				}
				if err == nil {
					atomic.AddInt64(&h.values[ti][pi][ri], 1)
					atomic.AddInt64(&counters[1], 1)
				}
			} else if err == nil {
				_ = atomic.LoadInt64(&h.values[ti][pi][ri])
				atomic.AddInt64(&counters[2], 1)
			}
		}

		if err != nil {
			// A transaction wounded while parked in a queue can be failed
			// either explicitly with ErrTxnWounded or, when the wound also
			// removed an ancestor lock, with ErrHierarchy during queue
			// revalidation. Both mean the transaction is dead.
			if !errors.Is(err, ErrTxnWounded) && !errors.Is(err, ErrHierarchy) {
				panic(fmt.Sprintf("unexpected lock error: %v", err))
			}
			if txn.State() != Wounded {
				panic(fmt.Sprintf("lock error %v on non-wounded txn state=%s", err, txn.State()))
			}
			atomic.AddInt64(&counters[3], 1)
			if rerr := h.mgr.Rollback(txn); rerr != nil {
				panic(fmt.Sprintf("wounded rollback: %v", rerr))
			}
			h.recordOutcome(txn, true)
			continue
		}
		if cerr := h.mgr.Commit(txn); cerr != nil {
			// The transaction may have been wounded after its last grant but
			// before Commit: it then takes the same rollback path as any
			// other wounded transaction.
			if !errors.Is(cerr, ErrTxnWounded) {
				panic(fmt.Sprintf("commit: %v", cerr))
			}
			atomic.AddInt64(&counters[3], 1)
			if rerr := h.mgr.Rollback(txn); rerr != nil {
				panic(fmt.Sprintf("post-commit wound rollback: %v", rerr))
			}
			h.recordOutcome(txn, true)
			continue
		}
		h.recordOutcome(txn, false)
	}
}

// chainToIX strengthens an IS ancestor chain to IX in support of an S->X row
// upgrade (S + IX composes to SIX on the ancestors).
func (h *stressHarness) chainToIX(txn *Transaction, ti, pi int) error {
	for _, res := range []Resource{h.db, h.tables[ti], h.pages[ti][pi]} {
		mode, ok := txn.HeldMode(res.Name)
		if !ok {
			return ErrHierarchy
		}
		if !intentionSatisfied(mode, IX) {
			if err := h.mgr.Upgrade(txn, res, IX); err != nil {
				return err
			}
		}
	}
	return nil
}

// assertInvariants validates every global safety invariant on a snapshot.
func (h *stressHarness) assertInvariants(t *testing.T) {
	t.Helper()
	snap := h.mgr.Snapshot()
	nodeByName := make(map[string]ResourceSnapshot, len(snap.Resources))
	for _, rs := range snap.Resources {
		nodeByName[rs.Res.Name] = rs

		// 1. Mutual exclusion: every pair of granted modes must be compatible.
		for i := 0; i < len(rs.Holders); i++ {
			for j := i + 1; j < len(rs.Holders); j++ {
				a, b := rs.Holders[i], rs.Holders[j]
				if !Compatible(a.Mode, b.Mode) {
					t.Fatalf("incompatible co-holders on %s: txn%d(%s) vs txn%d(%s)",
						rs.Res.Name, a.TxnTS, a.Mode, b.TxnTS, b.Mode)
				}
			}
		}

		// 2. Wait queues are ordered: upgrades lead, ordinary waiters sorted
		//    by ascending timestamp.
		seenOrdinal := false
		var lastTS uint64
		for _, w := range rs.Waiters {
			if w.Upgrade {
				if seenOrdinal {
					t.Fatalf("upgrade queued behind ordinary waiter on %s", rs.Res.Name)
				}
				continue
			}
			seenOrdinal = true
			if lastTS != 0 && w.TxnTS < lastTS {
				t.Fatalf("ordinary waiters out of timestamp order on %s", rs.Res.Name)
			}
			lastTS = w.TxnTS
		}
	}

	// 3. Hierarchy intentions: every granted descendant lock requires a
	//    strong enough intention lock on each ancestor.
	for _, rs := range snap.Resources {
		for _, holder := range rs.Holders {
			need := intentionMode(holder.Mode)
			parent := rs.Res.Parent
			for parent != "" {
				prs, ok := nodeByName[parent]
				if !ok {
					t.Fatalf("missing ancestor node %s", parent)
				}
				found := false
				for _, ph := range prs.Holders {
					if ph.TxnTS == holder.TxnTS && intentionSatisfied(ph.Mode, need) {
						found = true
					}
				}
				if !found {
					t.Fatalf("txn%d holds %s on %s without %s intention on ancestor %s",
						holder.TxnTS, holder.Mode, rs.Res.Name, need, parent)
				}
				parent = prs.Res.Parent
			}
		}
	}
}

func TestStressWoundWaitRace(t *testing.T) {
	if testing.Short() {
		t.Skip("short mode")
	}
	h := newStressHarness(t)

	const workers = 64 // well above the required 50+ concurrent transactions
	stop := make(chan struct{})
	var wg sync.WaitGroup
	var counters [4]int64 // writes, upgrades, reads, wounds

	// A very old, long-lived transaction periodically needs a hot row: it
	// must always eventually commit, proving old transactions never starve.
	senior := h.mgr.Begin()
	seniorCommits := int64(0)
	seniorDone := make(chan struct{})
	go func() {
		defer close(seniorDone)
		for i := 0; i < 20; i++ {
			select {
			case <-stop:
				return
			default:
			}
			if err := h.lockChain(senior, 0, 0, true); err != nil {
				panic(fmt.Sprintf("senior chain: %v", err))
			}
			if err := h.mgr.Acquire(senior, h.rows[0][0][0], X); err != nil {
				panic(fmt.Sprintf("senior acquire: %v", err))
			}
			atomic.AddInt64(&h.values[0][0][0], 1)
			if err := h.mgr.Commit(senior); err != nil {
				panic(fmt.Sprintf("senior commit: %v", err))
			}
			atomic.AddInt64(&seniorCommits, 1)
			senior = h.mgr.Begin()
			time.Sleep(2 * time.Millisecond)
		}
	}()

	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(id int) {
			defer wg.Done()
			h.runWorker(stop, id*7919+1, &counters)
		}(w)
	}

	// Background invariant checker: the whole point of the manager mutex is
	// that every observable snapshot must satisfy all safety invariants.
	checkerStop := make(chan struct{})
	checkerWG := sync.WaitGroup{}
	checkerWG.Add(1)
	go func() {
		defer checkerWG.Done()
		for {
			select {
			case <-checkerStop:
				return
			case <-time.After(5 * time.Millisecond):
				h.assertInvariants(t)
			}
		}
	}()

	time.Sleep(3 * time.Second)
	close(stop)
	wg.Wait()
	close(checkerStop)
	checkerWG.Wait()
	<-seniorDone

	t.Logf("writes=%d upgrades=%d reads=%d wounds=%d seniorCommits=%d",
		counters[0], counters[1], counters[2], counters[3], seniorCommits)

	if counters[0]+counters[1]+counters[2] == 0 {
		t.Fatal("no lock operations completed")
	}
	if seniorCommits != 20 {
		t.Fatalf("oldest transaction starvation: only %d/20 commits", seniorCommits)
	}

	// Final invariant pass plus full cleanup check.
	h.assertInvariants(t)
	snap := h.mgr.Snapshot()
	for _, rs := range snap.Resources {
		if len(rs.Holders) != 0 || len(rs.Waiters) != 0 {
			t.Fatalf("resource %s not clean after shutdown: holders=%v waiters=%v",
				rs.Res.Name, rs.Holders, rs.Waiters)
		}
	}

	// Every wounded transaction must have released all of its locks.
	h.mu.Lock()
	woundedSet := make(map[uint64]bool, len(h.wounded))
	for _, ts := range h.wounded {
		woundedSet[ts] = true
	}
	h.mu.Unlock()
	if len(woundedSet) == 0 {
		t.Fatal("stress run produced no wounds; contention profile too weak")
	}
	for _, rs := range snap.Resources {
		for _, holder := range rs.Holders {
			if woundedSet[holder.TxnTS] {
				t.Fatalf("wounded txn%d still holds %s on %s",
					holder.TxnTS, holder.Mode, rs.Res.Name)
			}
		}
	}
}
