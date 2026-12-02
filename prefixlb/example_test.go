package prefixlb_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-fedb1bebba/prefixlb"
)

func Example() {
	cfg := prefixlb.DefaultConfig()
	cfg.OverloadThreshold = 0.8
	balancer := prefixlb.New(cfg)

	const totalMemory = 8192
	for _, id := range []string{"llm-a", "llm-b", "llm-c"} {
		if err := balancer.AddReplica(id, true, 16, 4096); err != nil {
			panic(err)
		}
		if err := balancer.UpdateStatus(id, prefixlb.ReplicaStatus{
			TotalMemory: totalMemory,
		}); err != nil {
			panic(err)
		}
	}

	// 构造一段系统提示词 + 多轮历史对应的块哈希链。
	chain := make([]prefixlb.BlockHash, 6)
	var prev prefixlb.BlockHash
	for i := range chain {
		prev = prefixlb.HashBlock(prev, 256)
		chain[i] = prev
	}

	// 副本 llm-a 已缓存该会话的前 4 个块。
	if err := balancer.ReportCache("llm-a", chain[:4]); err != nil {
		panic(err)
	}

	decision, err := balancer.Route(prefixlb.Request{
		Key:    "conversation-123",
		Blocks: chain,
		Tokens: 320,
	})
	if err != nil {
		panic(err)
	}
	fmt.Println("routed to:", decision.ReplicaID)
	fmt.Println("matched blocks:", decision.MatchedBlocks)

	// 请求执行完成后登记真实缓存，并上报一次 LRU 驱逐同步。
	if err := balancer.Finish(decision.ReplicaID, 320, chain); err != nil {
		panic(err)
	}
	if _, err := balancer.ReportEviction("llm-a", chain[:1],
		time.Unix(1_700_000_000, 0)); err != nil {
		panic(err)
	}

	// 平滑摘除一个副本：不再接收新流量，在途请求可继续完成。
	if err := balancer.BeginDrain("llm-c"); err != nil {
		panic(err)
	}
	fmt.Println("available after drain:", balancer.AvailableReplicas())

	// 输出:
	// routed to: llm-a
	// matched blocks: 4
	// available after drain: [llm-a llm-b]
}
