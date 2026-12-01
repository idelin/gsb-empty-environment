package sched_test

import (
	"context"
	"fmt"
	"sync"
	"time"

	"prescreen.local/ps-59d261043b/cron"
	"prescreen.local/ps-59d261043b/sched"
)

// ExampleScheduler_recovery shows the end-to-end importable API: a virtual
// clock drives a downtime recovery, FireOnceNow emits exactly one catch-up
// instance for the latest missed slot, and the shared lease store makes the
// (jobID, scheduledTime) claim idempotent.
func ExampleScheduler_recovery() {
	ctx := context.Background()
	clock := sched.NewVirtualClock(time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC))
	jobs := sched.NewMemoryJobStore()
	leases := sched.NewMemoryLeaseStore()

	var mu sync.Mutex
	var fired []string
	handler := sched.HandlerFunc(func(_ context.Context, job *sched.Job, slot cron.Slot) error {
		mu.Lock()
		fired = append(fired, job.ID+"@"+slot.At.UTC().Format("15:04"))
		mu.Unlock()
		return nil
	})

	scheduler, err := sched.New(sched.Config{
		Clock:   clock,
		Jobs:    jobs,
		Leases:  leases,
		Handler: handler,
		OwnerID: "example-replica",
	})
	if err != nil {
		panic(err)
	}
	defer scheduler.Close()

	if err := scheduler.AddJob(ctx, &sched.Job{
		ID:          "reports-sync",
		Name:        "report synchronization",
		CronExpr:    "*/30 * * * *",
		Timezone:    "UTC",
		Concurrency: sched.ConcurrencyAllow,
		Misfire:     sched.MisfireFireOnceNow,
		Enabled:     true,
	}); err != nil {
		panic(err)
	}

	// The scheduler is down for 2h15m; recovery sees slots 09:30..11:00.
	clock.Advance(2*time.Hour + 15*time.Minute)
	if _, err := scheduler.Tick(ctx); err != nil {
		panic(err)
	}

	waitCtx, cancel := context.WithTimeout(ctx, 2*time.Second)
	defer cancel()
	if err := scheduler.WaitIdle(waitCtx); err != nil {
		panic(err)
	}

	mu.Lock()
	defer mu.Unlock()
	for _, entry := range fired {
		fmt.Println(entry)
	}
	// Output: reports-sync@11:00
}
