package calvin

import (
	"bytes"
	"context"
	"testing"
	"time"
)

// readThenDoubleWrite 是侦察事务的侦察函数：
// 读取 trigger 键并记录其版本，若 trigger 为偶数则把 target 写成固定值。
// 读集（trigger）由框架自动记录，写集动态返回。
func readThenDoubleWrite(trigger, target string, value uint64) func(context.Context, *ReconReader) (map[string][]byte, error) {
	return func(ctx context.Context, reader *ReconReader) (map[string][]byte, error) {
		raw, _, exists := reader.Get(trigger)
		if !exists {
			return map[string][]byte{}, nil
		}
		if decodeUint64(raw)%2 != 0 {
			return map[string][]byte{}, nil
		}
		return map[string][]byte{target: encodeUint64(value)}, nil
	}
}

// reconIncrement 是侦察事务：读取键当前值，返回 value+1 的写集（写自己）。
func reconIncrement(key string) func(context.Context, *ReconReader) (map[string][]byte, error) {
	return func(ctx context.Context, reader *ReconReader) (map[string][]byte, error) {
		raw, _, exists := reader.Get(key)
		cur := uint64(0)
		if exists {
			cur = decodeUint64(raw)
		}
		return map[string][]byte{key: encodeUint64(cur + 1)}, nil
	}
}

// TestRecon_DeterministicAbortAndResequence 验证：
// 当侦察键在同批次中被更早的全序事务修改时，所有副本都确定性中止该侦察
// 事务；调用方把它重定序到后续批次后成功提交，各副本最终状态逐字节一致。
func TestRecon_DeterministicAbortAndResequence(t *testing.T) {
	const replicaCount = 3
	type harness struct {
		rep *Replica
		net *SimNetwork
	}
	hs := make([]harness, replicaCount)
	for i := 0; i < replicaCount; i++ {
		rep, net := newTestReplica(t, int64(900+i), 3*time.Millisecond,
			map[string]uint64{"trigger": 10, "leaf": 0})
		hs[i] = harness{rep: rep, net: net}
	}
	defer func() {
		for _, h := range hs {
			h.net.Close()
		}
	}()

	// 全序：t0 先把 trigger 改成奇数（版本 +1），t1 的侦察快照仍是旧偶数版本。
	conflictBatch := []BatchItem{
		TxnSpec{
			ID:       "writer",
			ReadSet:  []string{"trigger"},
			WriteSet: []string{"trigger"},
			Procedure: func([]KV, []string) (map[string][]byte, error) {
				return map[string][]byte{"trigger": encodeUint64(11)}, nil
			},
		},
		ReconSpec{
			ID:    "recon-conflict",
			Recon: readThenDoubleWrite("trigger", "leaf", 777),
		},
	}

	var aborted []TxnResult
	for idx, h := range hs {
		results, err := h.rep.RunBatch(context.Background(), conflictBatch)
		if err != nil {
			t.Fatalf("replica %d RunBatch failed: %v", idx, err)
		}
		if results[0].Aborted || results[0].Error != nil {
			t.Fatalf("replica %d writer should commit: %+v", idx, results[0])
		}
		if !results[1].Aborted {
			t.Fatalf("replica %d expected deterministic abort of recon txn", idx)
		}
		if idx == 0 {
			aborted = results
		} else if results[1].Aborted != aborted[1].Aborted {
			t.Fatalf("abort decision diverged across replicas")
		}
	}

	// 中止事务没有产生任何写入：leaf 仍为初始 0，trigger 已为 11。
	for idx, h := range hs {
		if v, _, _ := h.rep.Get("leaf"); decodeUint64(v) != 0 {
			t.Fatalf("replica %d aborted txn leaked writes to leaf", idx)
		}
		if v, _, _ := h.rep.Get("trigger"); decodeUint64(v) != 11 {
			t.Fatalf("replica %d trigger unexpected value", idx)
		}
	}

	// 调用方重定序：仅把被中止的侦察事务放入新批次，此时版本稳定，应当提交。
	retryBatch := []BatchItem{
		ReconSpec{ID: "reconf-retry", Recon: readThenDoubleWrite("trigger", "leaf", 777)},
	}
	var baseline []byte
	for idx, h := range hs {
		results, err := h.rep.RunBatch(context.Background(), retryBatch)
		if err != nil {
			t.Fatalf("replica %d retry failed: %v", idx, err)
		}
		if results[0].Aborted {
			t.Fatalf("replica %d retry unexpectedly aborted: %s", idx, results[0].AbortReason)
		}
		// trigger 当前为奇数 11，侦察条件不满足，leaf 不被写；状态仍确定一致。
		state := h.rep.CanonicalState()
		if idx == 0 {
			baseline = state
		} else if !bytes.Equal(baseline, state) {
			t.Fatalf("replica %d diverged after resequence", idx)
		}
	}
}

// TestRecon_DynamicReadWriteSetCommits 验证无冲突时侦察事务的动态读写集
// 正常提交，且在多副本乱序网络下结果比特一致。
func TestRecon_DynamicReadWriteSetCommits(t *testing.T) {
	const replicaCount = 3
	type harness struct {
		rep *Replica
		net *SimNetwork
	}
	hs := make([]harness, replicaCount)
	initial := map[string]uint64{"counter-a": 5, "counter-b": 9}
	for i := 0; i < replicaCount; i++ {
		rep, net := newTestReplica(t, int64(1500+i), 3*time.Millisecond, initial)
		hs[i] = harness{rep: rep, net: net}
	}
	defer func() {
		for _, h := range hs {
			h.net.Close()
		}
	}()

	batch := []BatchItem{
		ReconSpec{ID: "inc-a", Recon: reconIncrement("counter-a")},
		ReconSpec{ID: "inc-b", Recon: reconIncrement("counter-b")},
		ReconSpec{ID: "inc-a-again", Recon: reconIncrement("counter-a")},
	}
	// 后两个侦察事务侦察的是批次起始快照（counter-a=5），但 inc-a 提交后
	// 版本变化，因此 inc-a-again 必须确定性中止；inc-b 无冲突正常提交。
	var baseline []byte
	for idx, h := range hs {
		results, err := h.rep.RunBatch(context.Background(), batch)
		if err != nil {
			t.Fatalf("replica %d RunBatch: %v", idx, err)
		}
		wantAbort := map[string]bool{"inc-a": false, "inc-b": false, "inc-a-again": true}
		for _, res := range results {
			if res.Aborted != wantAbort[res.ID] {
				t.Fatalf("replica %d txn %s abort=%v want=%v reason=%q",
					idx, res.ID, res.Aborted, wantAbort[res.ID], res.AbortReason)
			}
			if res.Error != nil {
				t.Fatalf("replica %d txn %s error: %v", idx, res.ID, res.Error)
			}
		}
		state := h.rep.CanonicalState()
		if idx == 0 {
			baseline = state
		} else if !bytes.Equal(baseline, state) {
			t.Fatalf("replica %d state diverged", idx)
		}
	}

	// 重定序中止事务后应成功，counter-a 从 6 再增到 7。
	retry := []BatchItem{ReconSpec{ID: "inc-a-retry", Recon: reconIncrement("counter-a")}}
	for idx, h := range hs {
		if _, err := h.rep.RunBatch(context.Background(), retry); err != nil {
			t.Fatalf("replica %d retry: %v", idx, err)
		}
		if v, _, _ := h.rep.Get("counter-a"); decodeUint64(v) != 7 {
			t.Fatalf("replica %d counter-a=%d want 7", idx, decodeUint64(v))
		}
		if v, _, _ := h.rep.Get("counter-b"); decodeUint64(v) != 10 {
			t.Fatalf("replica %d counter-b=%d want 10", idx, decodeUint64(v))
		}
		if state0 := hs[0].rep.CanonicalState(); !bytes.Equal(state0, h.rep.CanonicalState()) {
			t.Fatalf("replica %d diverged after retry", idx)
		}
	}
}
