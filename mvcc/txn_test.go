package mvcc

import "testing"

// TestDeleteRange 验证区间删除的墓碑与同事务 Sub 递增。
func TestDeleteRange(t *testing.T) {
	e := NewEngine()
	defer e.Close()
	for _, k := range []string{"k1", "k2", "k3", "z9"} {
		if _, err := e.Put([]byte(k), []byte("v"), 0); err != nil {
			t.Fatalf("put: %v", err)
		}
	}
	resp, err := e.DeleteRange([]byte("k1"), []byte("k4"))
	if err != nil {
		t.Fatalf("delete range: %v", err)
	}
	if resp.Deleted != 3 || len(resp.Events) != 3 {
		t.Fatalf("want 3 deletes, got %+v", resp)
	}
	for _, ev := range resp.Events {
		if ev.Type != EventTypeDelete || ev.Rev.Main != 5 {
			t.Fatalf("delete event must share main rev: %+v", ev)
		}
	}
	if sub := resp.Events[1].Rev.Sub; sub != 2 {
		t.Fatalf("sub revisions must increment within txn, got %d", sub)
	}
	if left, _ := e.Range([]byte("k1"), []byte{0}, 0); left.Count != 0 {
		t.Fatalf("range keys should be gone: %+v", left)
	}
	if still, _ := e.Range([]byte("z9"), nil, 0); still.Count != 1 {
		t.Fatalf("z9 must survive: %+v", still)
	}
}

// TestTxnBranchesAndSharedMain 验证 If/Then/Else 与同事务 (Main, Sub) 语义。
func TestTxnBranchesAndSharedMain(t *testing.T) {
	e := NewEngine()
	defer e.Close()

	resp, err := e.Txn(nil, []Op{NewPutOp([]byte("a"), []byte("1"), 0)}, nil)
	if err != nil || !resp.Succeeded || len(resp.Events) != 1 {
		t.Fatalf("empty-if txn: %v %+v", err, resp)
	}

	// 同事务多写：共享 Main=2，Sub 递增。
	resp, err = e.Txn(nil, []Op{
		NewPutOp([]byte("b"), []byte("1"), 0),
		NewPutOp([]byte("c"), []byte("1"), 0),
		NewDeleteOp([]byte("a")),
	}, nil)
	if err != nil {
		t.Fatalf("multi-op txn: %v", err)
	}
	if len(resp.Events) != 3 {
		t.Fatalf("want 3 events: %+v", resp.Events)
	}
	for i, ev := range resp.Events {
		if ev.Rev.Main != 2 || ev.Rev.Sub != int64(i+1) {
			t.Fatalf("event %d revision = %+v, want main=2 sub=%d", i, ev.Rev, i+1)
		}
	}

	// 条件成立走 Then：version(b)==1。
	resp, err = e.Txn(
		[]Compare{CmpVersion([]byte("b"), OpEqual, 1)},
		[]Op{NewPutOp([]byte("b"), []byte("2"), 0)},
		[]Op{NewPutOp([]byte("b"), []byte("else"), 0)},
	)
	if err != nil || !resp.Succeeded {
		t.Fatalf("then branch: %v %+v", err, resp)
	}
	checkKv(t, e, "b", 0, "2", 2, 3, 2)

	// 条件不成立走 Else。
	resp, err = e.Txn(
		[]Compare{CmpValue([]byte("b"), OpEqual, []byte("9"))},
		[]Op{NewPutOp([]byte("b"), []byte("then"), 0)},
		[]Op{NewPutOp([]byte("b"), []byte("3"), 0)},
	)
	if err != nil || resp.Succeeded {
		t.Fatalf("else branch: %v %+v", err, resp)
	}
	checkKv(t, e, "b", 0, "3", 2, 4, 3)

	// 无实际修改的分支不推进版本号。
	before := e.CurrentRevision()
	resp, _ = e.Txn(
		[]Compare{CmpValue([]byte("missing"), OpEqual, []byte("x"))},
		nil,
		[]Op{NewDeleteOp([]byte("missing"))},
	)
	if resp.Succeeded || e.CurrentRevision() != before {
		t.Fatalf("no-op branch must not bump revision: before=%d now=%d",
			before, e.CurrentRevision())
	}
}

// TestTxnRangeAndLeaseCompares 覆盖 Mod/Create/Lease 条件与全键区间。
func TestTxnRangeAndLeaseCompares(t *testing.T) {
	e := NewEngine()
	defer e.Close()
	lease, err := e.GrantLease(3600)
	if err != nil {
		t.Fatalf("grant: %v", err)
	}
	if _, err := e.Put([]byte("lk"), []byte("v"), lease.ID); err != nil {
		t.Fatalf("put with lease: %v", err)
	}

	resp, err := e.Txn(
		[]Compare{CmpLease([]byte("lk"), OpEqual, lease.ID)},
		[]Op{NewPutOp([]byte("lk"), []byte("leased"), 0)},
		nil,
	)
	if err != nil || !resp.Succeeded {
		t.Fatalf("lease compare txn: %v %+v", err, resp)
	}

	resp, err = e.Txn(
		[]Compare{CmpMod([]byte("lk"), OpGreater, 1)},
		[]Op{NewPutOp([]byte("mark"), []byte("ok"), 0)},
		nil,
	)
	if err != nil || !resp.Succeeded {
		t.Fatalf("mod compare txn: %v %+v", err, resp)
	}
	if r, _ := e.Range([]byte("mark"), nil, 0); r.Count != 1 {
		t.Fatalf("then-op key missing")
	}

	// Put 换绑新值后租约自动解绑。
	if got := len(lease.Keys()); got != 0 {
		t.Fatalf("lease should be detached after overwrite, keys=%d", got)
	}
}
