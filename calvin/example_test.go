package calvin_test

import (
	"bytes"
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-62a3d3ddd7/calvin"
)

// ExampleReplica 演示两个独立副本在不同乱序网络下执行同一全局事务序列，
// 最终得到字节一致的状态。
func ExampleReplica() {
	const partitions = 3
	newReplica := func(seed int64) (*calvin.Replica, *calvin.SimNetwork) {
		net := calvin.NewSimNetwork(partitions, seed, 2*time.Millisecond)
		rep := calvin.NewReplica(partitions, net, nil)
		rep.Seed("alice", []byte{0, 0, 0, 0, 0, 0, 0, 100})
		rep.Seed("bob", []byte{0, 0, 0, 0, 0, 0, 0, 20})
		return rep, net
	}

	rep1, net1 := newReplica(1)
	rep2, net2 := newReplica(2)
	defer net1.Close()
	defer net2.Close()

	// 定序层产出的同一全局全序，分别喂给两个独立副本。
	batch := []calvin.BatchItem{
		calvin.ReconSpec{
			ID: "recon-bump",
			Recon: func(ctx context.Context, reader *calvin.ReconReader) (map[string][]byte, error) {
				raw, _, _ := reader.Get("bob")
				next := append([]byte(nil), raw...)
				next[7]++
				return map[string][]byte{"bob": next}, nil
			},
		},
	}

	for _, rep := range []*calvin.Replica{rep1, rep2} {
		results, err := rep.RunBatch(context.Background(), batch)
		if err != nil {
			fmt.Println("error:", err)
			return
		}
		for _, res := range results {
			if res.Aborted {
				fmt.Println("aborted:", res.AbortReason)
			}
		}
	}

	fmt.Println("bit-identical:", bytes.Equal(rep1.CanonicalState(), rep2.CanonicalState()))
	// Output:
	// bit-identical: true
}
