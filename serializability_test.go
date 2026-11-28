package mvcc

import (
	"fmt"
	"math/rand"
	"testing"
)

type recordedOp struct {
	kind      byte // 'r', 'w', or 's'
	key       string
	value     string
	found     bool
	scanStart string
	scanEnd   string
	scanRows  map[string]string
}

type recordedTxn struct {
	ops []recordedOp
}

func TestRandomSchedulesAreSerializable(t *testing.T) {
	for seed := int64(1); seed <= 400; seed++ {
		t.Run(fmt.Sprintf("seed-%d", seed), func(t *testing.T) {
			runRandomSchedule(t, seed)
		})
	}
}

func runRandomSchedule(t *testing.T, seed int64) {
	t.Helper()
	rng := rand.New(rand.NewSource(seed))
	db := NewDB()
	defer db.Close()

	initial := map[string]string{}
	for i := 0; i < 3; i++ {
		key := fmt.Sprintf("k%d", i)
		value := fmt.Sprintf("v%d", i)
		initial[key] = value
		mustPut(t, db, key, value)
	}

	const txCount = 4
	type work struct {
		tx    *Txn
		plan  []recordedOp
		next  int
		rec   recordedTxn
		ended bool
	}
	workItems := make([]*work, 0, txCount)
	for i := 0; i < txCount; i++ {
		plan := make([]recordedOp, 0, 3)
		for j := 0; j < 4; j++ {
			key := fmt.Sprintf("k%d", rng.Intn(3))
			switch rng.Intn(3) {
			case 0:
				plan = append(plan, recordedOp{kind: 'r', key: key})
			case 1:
				plan = append(plan, recordedOp{
					kind:  'w',
					key:   key,
					value: fmt.Sprintf("t%d-%d", i, j),
				})
			case 2:
				bounds := []string{"", "k0", "k1", "k2", "k3"}
				lo := rng.Intn(len(bounds) - 1)
				hi := lo + 1 + rng.Intn(len(bounds)-1-lo)
				plan = append(plan, recordedOp{
					kind:      's',
					scanStart: bounds[lo],
					scanEnd:   bounds[hi],
				})
			}
		}
		workItems = append(workItems, &work{tx: db.Begin(), plan: plan})
	}

	remaining := txCount
	for remaining > 0 {
		w := workItems[rng.Intn(txCount)]
		if w.ended {
			continue
		}
		if w.next < len(w.plan) {
			op := w.plan[w.next]
			w.next++
			switch op.kind {
			case 'r':
				value, err := w.tx.Get(op.key)
				if err != nil {
					_ = w.tx.Abort()
					w.ended = true
					remaining--
					continue
				}
				op.found = true
				op.value = value.(string)
			case 'w':
				if err := w.tx.Put(op.key, op.value); err != nil {
					_ = w.tx.Abort()
					w.ended = true
					remaining--
					continue
				}
			case 's':
				rows, err := w.tx.Scan(op.scanStart, op.scanEnd)
				if err != nil {
					_ = w.tx.Abort()
					w.ended = true
					remaining--
					continue
				}
				op.scanRows = make(map[string]string, len(rows))
				for _, row := range rows {
					op.scanRows[row.Key] = row.Value.(string)
				}
			}
			w.rec.ops = append(w.rec.ops, op)
			continue
		}

		_ = w.tx.Commit()
		w.ended = true
		remaining--
	}

	committed := make([]recordedTxn, 0, txCount)
	actual := make(map[string]string)
	check := db.Begin()
	rows, err := check.ScanAll()
	if err != nil {
		t.Fatal(err)
	}
	_ = check.Abort()
	for _, row := range rows {
		actual[row.Key] = row.Value.(string)
	}

	for _, w := range workItems {
		if w.tx.Status() == StatusCommitted {
			committed = append(committed, w.rec)
		}
	}
	if !hasSerialOrder(initial, actual, committed) {
		t.Fatalf("seed %d produced a non-serializable committed history", seed)
	}
}

func hasSerialOrder(initial, actual map[string]string, txns []recordedTxn) bool {
	used := make([]bool, len(txns))
	order := make([]int, 0, len(txns))
	var search func() bool
	search = func() bool {
		if len(order) == len(txns) {
			return equalState(actual, simulate(initial, txns, order))
		}
		for i := range txns {
			if used[i] {
				continue
			}
			used[i] = true
			order = append(order, i)
			if search() {
				return true
			}
			order = order[:len(order)-1]
			used[i] = false
		}
		return false
	}
	return search()
}

func simulate(initial map[string]string, txns []recordedTxn, order []int) map[string]string {
	state := make(map[string]string, len(initial))
	for key, value := range initial {
		state[key] = value
	}
	for _, idx := range order {
		for _, op := range txns[idx].ops {
			switch op.kind {
			case 'r':
				if value, ok := state[op.key]; ok {
					if !op.found || value != op.value {
						return nil
					}
				} else if op.found {
					return nil
				}
			case 'w':
				state[op.key] = op.value
			case 's':
				visible := make(map[string]string)
				for key, value := range state {
					if key >= op.scanStart && key < op.scanEnd {
						visible[key] = value
					}
				}
				if !equalState(visible, op.scanRows) {
					return nil
				}
			}
		}
	}
	return state
}

func equalState(a, b map[string]string) bool {
	if b == nil || len(a) != len(b) {
		return false
	}
	for key, value := range a {
		if b[key] != value {
			return false
		}
	}
	return true
}
