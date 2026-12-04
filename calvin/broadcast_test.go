package calvin

import (
	"context"
	"testing"
	"time"
)

// TestCrossPartitionReadBroadcast 显式验证读结果广播路径：
// src 与 dst 位于不同分片，写属分片必须阻塞等待读属分片的远程读消息，
// 确定性过程才能基于完整读视图计算；同时验证零延迟保序网络下行为不变。
func TestCrossPartitionReadBroadcast(t *testing.T) {
	for _, maxDelay := range []time.Duration{0, 3 * time.Millisecond} {
		t.Run(maxDelay.String(), func(t *testing.T) {
			net := NewSimNetwork(testPartitions, 77, maxDelay)
			defer net.Close()
			rep := NewReplica(testPartitions, net, nil)

			if rep.PartitionOf("src") == rep.PartitionOf("dst") {
				t.Fatal("test keys must live on different partitions")
			}
			rep.Seed("src", encodeUint64(42))
			rep.Seed("dst", encodeUint64(8))

			var sawRemoteValue uint64
			batch := []BatchItem{
				TxnSpec{
					ID:       "move",
					ReadSet:  []string{"src", "dst"},
					WriteSet: []string{"src", "dst"},
					Procedure: func(reads []KV, absent []string) (map[string][]byte, error) {
						src, _ := readUint64(reads, "src")
						dst, _ := readUint64(reads, "dst")
						sawRemoteValue = src
						return map[string][]byte{
							"src": encodeUint64(src - 10),
							"dst": encodeUint64(dst + 10),
						}, nil
					},
				},
			}
			results, err := rep.RunBatch(context.Background(), batch)
			if err != nil {
				t.Fatalf("RunBatch: %v", err)
			}
			if results[0].Aborted || results[0].Error != nil {
				t.Fatalf("txn failed: %+v", results[0])
			}
			if sawRemoteValue != 42 {
				t.Fatalf("procedure did not observe remote read value: got %d want 42", sawRemoteValue)
			}
			if v, _, _ := rep.Get("src"); decodeUint64(v) != 32 {
				t.Fatalf("src=%d want 32", decodeUint64(v))
			}
			if v, _, _ := rep.Get("dst"); decodeUint64(v) != 18 {
				t.Fatalf("dst=%d want 18", decodeUint64(v))
			}
			if maxDelay > 0 && net.SentCount() == 0 {
				t.Fatal("expected cross-partition read messages on delayed network")
			}
		})
	}
}

// TestRunBatch_EmptyAndReadOnly 覆盖空批次与纯读多分区事务的边界路径。
func TestRunBatch_EmptyAndReadOnly(t *testing.T) {
	net := NewSimNetwork(testPartitions, 5, 2*time.Millisecond)
	defer net.Close()
	rep := NewReplica(testPartitions, net, nil)
	rep.Seed("x", encodeUint64(1))
	rep.Seed("y", encodeUint64(2))

	if _, err := rep.RunBatch(context.Background(), nil); err != nil {
		t.Fatalf("empty batch failed: %v", err)
	}

	observed := uint64(0)
	readOnly := TxnSpec{
		ID:      "ro",
		ReadSet: []string{"x", "y"},
		Procedure: func(reads []KV, absent []string) (map[string][]byte, error) {
			xv, _ := readUint64(reads, "x")
			yv, _ := readUint64(reads, "y")
			observed = xv + yv
			return map[string][]byte{}, nil
		},
	}
	results, err := rep.RunBatch(context.Background(), []BatchItem{readOnly})
	if err != nil {
		t.Fatalf("read-only batch: %v", err)
	}
	if results[0].Aborted || results[0].Error != nil {
		t.Fatalf("read-only txn failed: %+v", results[0])
	}
	if observed != 3 {
		t.Fatalf("read-only txn observed=%d want 3", observed)
	}
	// 纯读事务不应改动任何数据版本。
	if _, ver, _ := rep.Get("x"); ver != 1 {
		t.Fatalf("read-only txn mutated version: %d", ver)
	}
}

// TestRunBatch_DuplicateIDRejected 保证批次内重复事务 ID 被快速拒绝。
func TestRunBatch_DuplicateIDRejected(t *testing.T) {
	net := NewSimNetwork(testPartitions, 1, time.Millisecond)
	defer net.Close()
	rep := NewReplica(testPartitions, net, nil)
	items := []BatchItem{
		TxnSpec{ID: "same", WriteSet: []string{"x"}, Procedure: setProc(1)},
		TxnSpec{ID: "same", WriteSet: []string{"y"}, Procedure: setProc(2)},
	}
	if _, err := rep.RunBatch(context.Background(), items); err == nil {
		t.Fatal("expected error on duplicate transaction id")
	}
}
