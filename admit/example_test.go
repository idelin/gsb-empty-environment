package admit_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-d6cc08b3c6/admit"
)

// ExampleManager_preemption shows the end-to-end admission, preemption and
// aging restore flow with a deterministic clock.
func ExampleManager_preemption() {
	clk := &fakeClock{t: time.Unix(1_700_000_000, 0)}
	m, err := admit.NewManager(admit.Config{
		GpuTotalBytes:    16 * tKB,
		GpuMinBlockBytes: tKB,
		HostSwapCapacity: 64 * tKB,
		AgingInterval:    time.Second,
		Clock:            clk.now,
	})
	if err != nil {
		panic(err)
	}

	// Four low-priority 4KiB jobs fill the 16KiB pool.
	for i, id := range []string{"batch-0", "batch-1", "batch-2", "batch-3"} {
		if _, err := m.Admit(admit.Request{
			ID: id, TenantID: "batch", Priority: 1,
			MemBytes: 4 * tKB, RunCost: uint64(10 + i),
		}); err != nil {
			panic(err)
		}
	}

	// An 8KiB high-priority request needs a whole 8KiB slot; the planner
	// picks the cheaper pair [batch-0, batch-1].
	high, err := m.Admit(admit.Request{ID: "online-high", TenantID: "online", Priority: 10, MemBytes: 8 * tKB})
	if err != nil {
		panic(err)
	}
	fmt.Println("high addr:", high.Addr)
	for _, id := range []string{"batch-0", "batch-1"} {
		job, _ := m.GetJob(id)
		fmt.Println(id, job.State)
	}

	// When the high-priority job finishes, its block is freed and the aging
	// reclaim pass restores the swapped batch jobs.
	clk.advance(5 * time.Second)
	if err := m.Complete("online-high"); err != nil {
		panic(err)
	}
	for _, id := range []string{"batch-0", "batch-1"} {
		job, _ := m.GetJob(id)
		fmt.Println(id, job.State)
	}

	// Output:
	// high addr: 0
	// batch-0 swapped
	// batch-1 swapped
	// batch-0 running
	// batch-1 running
}
