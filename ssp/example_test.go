package ssp_test

import (
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-ab02ff8c87/ssp"
)

// ExampleCoordinator 演示 SSP 协调器的典型用法：加入 Worker、按步读快照、
// 提交梯度增量，以及用虚拟时钟驱动健康检查。
func ExampleCoordinator() {
	ctx := context.Background()
	coord := ssp.NewCoordinator(ssp.Options{Staleness: 2})

	worker, err := coord.Join("worker-0")
	if err != nil {
		panic(err)
	}

	snap, err := worker.Read(ctx, 0)
	if err != nil {
		panic(err)
	}
	fmt.Println("cutoff:", snap.Cutoff, "min:", snap.MinClock)

	if err := worker.Commit(0, []float64{0.5}); err != nil {
		panic(err)
	}

	fakeClock := ssp.NewFakeClock(time.Unix(0, 0))
	monitor := ssp.NewHealthMonitor(coord, fakeClock, time.Second)
	fmt.Println("evictions:", len(monitor.Reap()))
	fmt.Println("min_clock:", coord.MinClock())

	// Output:
	// cutoff: -3 min: 0
	// evictions: 0
	// min_clock: 0
}
