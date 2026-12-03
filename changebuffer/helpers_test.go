package changebuffer

import (
	"fmt"
	"math/rand"
	"testing"
)

// mutation is one deterministic random operation in a differential stream.
type mutation struct {
	typ     OpType
	rid     RID
	payload []byte
}

func randomRID(rng *rand.Rand, keyCount, pkCount int) RID {
	return RID{Key: int64(rng.Intn(keyCount)), PK: int64(rng.Intn(pkCount))}
}

// randomMutation draws a weighted Insert / DeleteMark / DeletePurge.
func randomMutation(rng *rand.Rand, keyCount, pkCount, maxPayload int) mutation {
	m := mutation{rid: randomRID(rng, keyCount, pkCount)}
	switch x := rng.Float64(); {
	case x < 0.5:
		m.typ = OpInsert
		n := rng.Intn(maxPayload + 1)
		m.payload = make([]byte, n)
		if n > 0 {
			_, _ = rng.Read(m.payload)
		}
	case x < 0.8:
		m.typ = OpDeleteMark
	default:
		m.typ = OpDeletePurge
	}
	return m
}

func applyMutationEngine(e *Engine, m mutation) error {
	switch m.typ {
	case OpInsert:
		return e.Insert(m.rid, m.payload)
	case OpDeleteMark:
		return e.DeleteMark(m.rid)
	case OpDeletePurge:
		return e.DeletePurge(m.rid)
	}
	return fmt.Errorf("unknown mutation %v", m.typ)
}

func applyMutationReference(r *Reference, m mutation) error {
	switch m.typ {
	case OpInsert:
		return r.Insert(m.rid, m.payload)
	case OpDeleteMark:
		return r.DeleteMark(m.rid)
	case OpDeletePurge:
		return r.DeletePurge(m.rid)
	}
	return fmt.Errorf("unknown mutation %v", m.typ)
}

func snapshotMap(recs []Record) map[RID]Record {
	out := make(map[RID]Record, len(recs))
	for _, r := range recs {
		out[r.RID] = r
	}
	return out
}

// compareSnapshots merges the engine (lazy buffer) and compares its full
// ordered logical snapshot against the synchronous reference.
func compareSnapshots(t *testing.T, eng *Engine, ref *Reference, label string) {
	t.Helper()
	es, err := eng.ScanAll()
	if err != nil {
		t.Fatalf("%s: engine ScanAll: %v", label, err)
	}
	rs := ref.Snapshot()
	if recordsEqual(es, rs) {
		return
	}
	t.Fatalf("%s: snapshot mismatch (engine=%d records, reference=%d)\nfirst diff: %s",
		label, len(es), len(rs), firstRecordDiff(es, rs))
}

func firstRecordDiff(a, b []Record) string {
	n := len(a)
	if len(b) < n {
		n = len(b)
	}
	for i := 0; i < n; i++ {
		if a[i].RID != b[i].RID || a[i].State != b[i].State {
			return fmt.Sprintf("index %d: eng=%+v ref=%+v", i, a[i], b[i])
		}
		if string(a[i].Payload) != string(b[i].Payload) {
			return fmt.Sprintf("index %d payload: eng=%q ref=%q", i, a[i].Payload, b[i].Payload)
		}
	}
	return fmt.Sprintf("prefix equal up to %d; tail eng=%v ref=%v", n, a[n:], b[n:])
}

func compareGet(t *testing.T, eng *Engine, ref *Reference, rid RID, label string) {
	t.Helper()
	er, eok, err := eng.Get(rid)
	if err != nil {
		t.Fatalf("%s: engine Get %+v: %v", label, rid, err)
	}
	rr, rok := ref.Get(rid)
	if eok != rok {
		t.Fatalf("%s: Get %+v presence eng=%v ref=%v", label, rid, eok, rok)
	}
	if eok && (er.State != rr.State || string(er.Payload) != string(rr.Payload)) {
		t.Fatalf("%s: Get %+v mismatch eng=%+v ref=%+v", label, rid, er, rr)
	}
}

func compareScanRange(t *testing.T, eng *Engine, ref *Reference, from, to RID, label string) {
	t.Helper()
	var es []Record
	if err := eng.Scan(from, to, func(r Record) bool {
		es = append(es, r)
		return true
	}); err != nil {
		t.Fatalf("%s: engine scan: %v", label, err)
	}
	var rs []Record
	if err := ref.Scan(from, to, func(r Record) bool {
		rs = append(rs, r)
		return true
	}); err != nil {
		t.Fatalf("%s: reference scan: %v", label, err)
	}
	if !recordsEqual(es, rs) {
		t.Fatalf("%s: scan [%+v,%+v] mismatch:\n%s", label, from, to, firstRecordDiff(es, rs))
	}
}

func newTestEngine(t *testing.T, cfg EngineConfig) *Engine {
	t.Helper()
	eng, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine: %v", err)
	}
	t.Cleanup(func() { _ = eng.Close() })
	return eng
}
