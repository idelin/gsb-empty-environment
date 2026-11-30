package mvcc

import (
	"errors"
	"sort"
	"testing"
)

// TestMultiGenerationLifecycle 验证创建、多次修改、墓碑、重建的版本语义。
func TestMultiGenerationLifecycle(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	r1, err := e.Put([]byte("k"), []byte("v1"), 0)
	if err != nil {
		t.Fatalf("put v1: %v", err)
	}
	if r1.Header.Revision != 1 {
		t.Fatalf("first revision = %d, want 1", r1.Header.Revision)
	}
	checkKv(t, e, "k", 0, "v1", 1, 1, 1)

	if _, err := e.Put([]byte("k"), []byte("v2"), 0); err != nil {
		t.Fatalf("put v2: %v", err)
	}
	checkKv(t, e, "k", 0, "v2", 1, 2, 2)

	if _, err := e.Put([]byte("k"), []byte("v3"), 0); err != nil {
		t.Fatalf("put v3: %v", err)
	}
	checkKv(t, e, "k", 0, "v3", 1, 3, 3)

	del, err := e.Delete([]byte("k"))
	if err != nil {
		t.Fatalf("delete: %v", err)
	}
	if !del.Deleted || del.Header.Revision != 4 {
		t.Fatalf("unexpected delete response: %+v", del)
	}
	if resp, _ := e.Range([]byte("k"), nil, 0); resp.Count != 0 {
		t.Fatalf("key should be absent after delete, count=%d", resp.Count)
	}
	again, _ := e.Delete([]byte("k"))
	if again.Deleted || again.Header.Revision != 4 {
		t.Fatalf("redundant delete should be a no-op: %+v", again)
	}

	// 重建：开启新 Generation，Version 重置为 1，CreateRevision 更新。
	if _, err := e.Put([]byte("k"), []byte("w1"), 0); err != nil {
		t.Fatalf("recreate: %v", err)
	}
	checkKv(t, e, "k", 0, "w1", 5, 5, 1)
	if _, err := e.Put([]byte("k"), []byte("w2"), 0); err != nil {
		t.Fatalf("update recreated: %v", err)
	}
	checkKv(t, e, "k", 0, "w2", 5, 6, 2)

	checkHistory := func(atRev int64, wantVal string, wantExists bool) {
		t.Helper()
		resp, err := e.Range([]byte("k"), nil, atRev)
		if err != nil {
			t.Fatalf("range at %d: %v", atRev, err)
		}
		if wantExists {
			if resp.Count != 1 || string(resp.Kvs[0].Value) != wantVal {
				t.Fatalf("atRev=%d want %s, got %+v", atRev, wantVal, resp)
			}
		} else if resp.Count != 0 {
			t.Fatalf("atRev=%d should be tombstoned, got %+v", atRev, resp)
		}
	}
	checkHistory(1, "v1", true)
	checkHistory(2, "v2", true)
	checkHistory(3, "v3", true)
	checkHistory(4, "", false)
	checkHistory(5, "w1", true)
	checkHistory(6, "w2", true)
}

func checkKv(t *testing.T, e *Engine, key string, atRev int64, wantVal string,
	wantCreate, wantMod, wantVersion int64) {
	t.Helper()
	resp, err := e.Range([]byte(key), nil, atRev)
	if err != nil {
		t.Fatalf("range %s: %v", key, err)
	}
	if resp.Count != 1 {
		t.Fatalf("expected one kv for %s, got %d", key, resp.Count)
	}
	kv := resp.Kvs[0]
	if string(kv.Value) != wantVal || kv.CreateRevision != wantCreate ||
		kv.ModRevision != wantMod || kv.Version != wantVersion {
		t.Fatalf("kv mismatch for %s: value=%s create=%d mod=%d version=%d",
			key, kv.Value, kv.CreateRevision, kv.ModRevision, kv.Version)
	}
}

// TestRangeSnapshotErrorsAndBounds 验证压缩/未来版本校验与区间扫描。
func TestRangeSnapshotErrorsAndBounds(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	keys := []string{"a1", "a2", "b1", "c1"}
	for i, k := range keys {
		if _, err := e.Put([]byte(k), []byte(k+"-v"), 0); err != nil {
			t.Fatalf("put %s: %v", k, err)
		} else if e.CurrentRevision() != int64(i+1) {
			t.Fatalf("current rev drift")
		}
	}

	if _, err := e.Range([]byte("a1"), nil, 99); !errors.Is(err, ErrFutureRev) {
		t.Fatalf("want ErrFutureRev, got %v", err)
	}

	resp, err := e.Range([]byte("a1"), []byte("c1"), 0)
	if err != nil {
		t.Fatalf("range: %v", err)
	}
	var got []string
	for _, kv := range resp.Kvs {
		got = append(got, string(kv.Key))
	}
	sort.Strings(got)
	if len(got) != 3 || got[0] != "a1" || got[1] != "a2" || got[2] != "b1" {
		t.Fatalf("unexpected range result: %v", got)
	}

	if _, err := e.Compact(2); err != nil {
		t.Fatalf("compact: %v", err)
	}
	if _, err := e.Range([]byte("a1"), nil, 1); !errors.Is(err, ErrCompacted) {
		t.Fatalf("want ErrCompacted, got %v", err)
	}
	if r, err := e.Range([]byte("a1"), nil, 2); err != nil || r.Count != 1 {
		t.Fatalf("read at compact rev failed: %v %+v", err, r)
	}
	checkKv(t, e, "c1", 0, "c1-v", 4, 4, 1)
	if _, err := e.Compact(1); !errors.Is(err, ErrCompacted) {
		t.Fatalf("re-compact below watermark should fail, got %v", err)
	}
}

// TestBTreeOrderedIndex 对自研 B 树做插入/查找/顺序遍历压力验证。
func TestBTreeOrderedIndex(t *testing.T) {
	tr := &bTree{}
	const n = 500
	for i := 0; i < n; i++ {
		k := []byte("key-" + itoa(i))
		tr.insert(k, newKeyIndex(k))
		if _, ok := tr.get(k); !ok {
			t.Fatalf("missing key %s after insert", k)
		}
	}
	var ordered []string
	tr.inorder(func(ki *keyIndex) bool {
		ordered = append(ordered, string(ki.key))
		return true
	})
	if len(ordered) != n {
		t.Fatalf("inorder count = %d, want %d", len(ordered), n)
	}
	sorted := append([]string(nil), ordered...)
	sort.Strings(sorted)
	for i := range sorted {
		if sorted[i] != ordered[i] {
			t.Fatalf("b-tree inorder not sorted at %d: %s != %s", i, ordered[i], sorted[i])
		}
	}
	if _, ok := tr.get([]byte("absent")); ok {
		t.Fatalf("absent key unexpectedly found")
	}
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	return string(buf[pos:])
}
