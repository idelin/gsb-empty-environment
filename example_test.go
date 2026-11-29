package pagedattention_test

import (
	"fmt"

	pagedattention "prescreen.local/ps-ec313c38c2"
)

func ExampleScheduler() {
	cfg := pagedattention.DefaultConfig()
	cfg.BlockSize = 2
	cfg.NumGPUBlocks = 8
	cfg.NumCPUBlocks = 8
	cfg.MaxNumBatchedTokens = 8

	sched, err := pagedattention.NewScheduler(cfg)
	if err != nil {
		panic(err)
	}
	if _, err := sched.AddRequest(pagedattention.Request{
		ID:           "hello",
		Prompt:       []pagedattention.TokenID{1, 2, 3, 4},
		MaxNewTokens: 2,
	}); err != nil {
		panic(err)
	}

	for {
		if _, err := sched.Step(); err != nil {
			panic(err)
		}
		if sched.Stats().Finished == 1 {
			break
		}
	}
	fmt.Println("requests finished:", sched.Stats().Finished)
	// Output:
	// requests finished: 1
}
