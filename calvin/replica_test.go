package calvin

import (
	"bytes"
	"context"
	"encoding/binary"
	"fmt"
	"math/rand"
	"testing"
	"time"
)

const testPartitions = 4

// newTestReplica 创建一个带独立乱序网络种子的副本，并预置相同初始数据。
func newTestReplica(t *testing.T, seed int64, maxDelay time.Duration, initial map[string]uint64) (*Replica, *SimNetwork) {
	t.Helper()
	net := NewSimNetwork(testPartitions, seed, maxDelay)
	rep := NewReplica(testPartitions, net, nil)
	keys := make([]string, 0, len(initial))
	for key := range initial {
		keys = append(keys, key)
	}
	// 排序后播种，保证各副本初始状态逐字节一致。
	for _, key := range keys {
		rep.Seed(key, encodeUint64(initial[key]))
	}
	return rep, net
}

func encodeUint64(v uint64) []byte {
	b := make([]byte, 8)
	binary.BigEndian.PutUint64(b, v)
	return b
}

func decodeUint64(b []byte) uint64 { return binary.BigEndian.Uint64(b) }

// readUint64 从读视图中按键取值，不依赖 testing，可在确定性过程内使用。
func readUint64(reads []KV, key string) (uint64, bool) {
	for _, kv := range reads {
		if kv.Key == key {
			return decodeUint64(kv.Value), true
		}
	}
	return 0, false
}

// mustRead 从读结果中取键值，缺失即失败。
func mustRead(t *testing.T, reads []KV, key string) uint64 {
	t.Helper()
	if v, ok := readUint64(reads, key); ok {
		return v
	}
	t.Fatalf("key %q missing from read view", key)
	return 0
}

// transferProc 是确定性转账过程：from 减额、to 加额，读写集由调用方声明。
func transferProc(from, to string, amount uint64) DeterministicFunc {
	return func(reads []KV, absent []string) (map[string][]byte, error) {
		fv, ok1 := readUint64(reads, from)
		tv, ok2 := readUint64(reads, to)
		if !ok1 || !ok2 {
			return nil, fmt.Errorf("transfer missing read keys: %s=%v %s=%v", from, ok1, to, ok2)
		}
		if fv < amount {
			return nil, fmt.Errorf("insufficient balance on %s: %d < %d", from, fv, amount)
		}
		return map[string][]byte{
			from: encodeUint64(fv - amount),
			to:   encodeUint64(tv + amount),
		}, nil
	}
}

// setProc 是确定性写过程：把目标键写成固定值。
func setProc(value uint64) DeterministicFunc {
	return func(reads []KV, absent []string) (map[string][]byte, error) {
		return map[string][]byte{"ctrl": encodeUint64(value)}, nil
	}
}

func TestRunBatch_SingleReplicaAppliesAndVersions(t *testing.T) {
	rep, net := newTestReplica(t, 1, 2*time.Millisecond, map[string]uint64{"a": 100, "b": 20})
	defer net.Close()

	batch := []BatchItem{
		TxnSpec{
			ID:        "transfer-1",
			ReadSet:   []string{"a", "b"},
			WriteSet:  []string{"a", "b"},
			Procedure: transferProc("a", "b", 30),
		},
		TxnSpec{
			ID:        "set-1",
			ReadSet:   nil,
			WriteSet:  []string{"ctrl"},
			Procedure: setProc(7),
		},
	}
	results, err := rep.RunBatch(context.Background(), batch)
	if err != nil {
		t.Fatalf("RunBatch failed: %v", err)
	}
	for _, res := range results {
		if res.Aborted || res.Error != nil {
			t.Fatalf("txn %s unexpected abort/error: abort=%v err=%v", res.ID, res.Aborted, res.Error)
		}
	}

	v, ver, ok := rep.Get("a")
	if !ok || decodeUint64(v) != 70 || ver != 2 {
		t.Fatalf("unexpected a state: value=%d version=%d exists=%v", decodeUint64(v), ver, ok)
	}
	v, ver, ok = rep.Get("b")
	if !ok || decodeUint64(v) != 50 || ver != 2 {
		t.Fatalf("unexpected b state: value=%d version=%d", decodeUint64(v), ver)
	}
	v, ver, ok = rep.Get("ctrl")
	if !ok || decodeUint64(v) != 7 || ver != 1 {
		t.Fatalf("unexpected ctrl state: value=%d version=%d", decodeUint64(v), ver)
	}
}

// TestReplicas_BitIdenticalUnderReorderedNetwork 是核心验收测试：
// 三个副本使用不同的网络随机种子（各自独立乱序），执行同一事务序列，
// 最终规范状态必须逐字节相同，且模拟网络确实观测到了乱序。
func TestReplicas_BitIdenticalUnderReorderedNetwork(t *testing.T) {
	const replicas = 3
	initial := map[string]uint64{}
	for i := 0; i < 24; i++ {
		initial[fmt.Sprintf("acct%02d", i)] = uint64(1000 + i*10)
	}

	type replicaHarness struct {
		rep *Replica
		net *SimNetwork
	}
	harnesses := make([]replicaHarness, replicas)
	for i := 0; i < replicas; i++ {
		rep, net := newTestReplica(t, int64(100+i), 3*time.Millisecond, initial)
		harnesses[i] = replicaHarness{rep: rep, net: net}
	}
	defer func() {
		for _, h := range harnesses {
			h.net.Close()
		}
	}()

	// 用独立 RNG 生成事务负载，再把同一负载喂给所有副本，保证输入序列一致。
	loadRng := rand.New(rand.NewSource(424242))
	var totalSum uint64
	for _, v := range initial {
		totalSum += v
	}

	const batches = 12
	const batchSize = 16
	for b := 0; b < batches; b++ {
		items := make([]BatchItem, batchSize)
		keys := make([]string, 0, len(initial))
		for key := range initial {
			keys = append(keys, key)
		}
		for i := 0; i < batchSize; i++ {
			from := keys[loadRng.Intn(len(keys))]
			to := keys[loadRng.Intn(len(keys))]
			for to == from {
				to = keys[loadRng.Intn(len(keys))]
			}
			amount := uint64(1 + loadRng.Intn(50))
			items[i] = TxnSpec{
				ID:        fmt.Sprintf("b%02d-t%02d", b, i),
				ReadSet:   []string{from, to},
				WriteSet:  []string{from, to},
				Procedure: transferProc(from, to, amount),
			}
		}

		// 各副本独立执行同一批次（网络乱序各不相同）。
		var baseline []byte
		for idx, h := range harnesses {
			results, err := h.rep.RunBatch(context.Background(), items)
			if err != nil {
				t.Fatalf("replica %d batch %d failed: %v", idx, b, err)
			}
			for _, res := range results {
				if res.Error != nil {
					t.Fatalf("replica %d txn %s error: %v", idx, res.ID, res.Error)
				}
				if res.Aborted {
					t.Fatalf("plain txn %s should never abort", res.ID)
				}
			}
			state := h.rep.CanonicalState()
			if idx == 0 {
				baseline = state
			} else if !bytes.Equal(baseline, state) {
				t.Fatalf("replica %d diverged from replica 0 after batch %d", idx, b)
			}
		}
	}

	// 不变量：转账不改变全局资金总量。
	var gotSum uint64
	for key := range initial {
		v, _, ok := harnesses[0].rep.Get(key)
		if !ok {
			t.Fatalf("key %s vanished", key)
		}
		gotSum += decodeUint64(v)
	}
	if gotSum != totalSum {
		t.Fatalf("conservation violated: got %d want %d", gotSum, totalSum)
	}

	// 证明乱序确实发生过（否则测试没有覆盖到延迟乱序路径）。
	var inversions int64
	var sent int64
	for _, h := range harnesses {
		inversions += h.net.InversionCount()
		sent += h.net.SentCount()
	}
	if sent == 0 {
		t.Fatal("expected cross-partition read messages to be sent")
	}
	if inversions == 0 {
		t.Fatal("expected reordered delivery but observed no inversions")
	}
	t.Logf("sent=%d inversions=%d", sent, inversions)
}
