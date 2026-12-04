package repqueue_test

import (
	"fmt"

	rq "prescreen.local/ps-2dd3545eeb/repqueue"
)

// ExampleKernel_Failover shows the canonical SAC failover flow: the
// earliest registered consumer receives the batch; on its offline event the
// unacked messages return to the queue head in order and the hot standby
// takes over with incremented DeliveryCount.
func ExampleKernel_Failover() {
	k := rq.NewKernel(rq.Config{Mode: rq.SAC})
	_ = k.ConsumerUp("consumer-a")
	_ = k.ConsumerUp("consumer-b")
	_, _ = k.Enqueue("m1", []byte("one"), nil)
	_, _ = k.Enqueue("m2", []byte("two"), nil)

	first, _ := k.Checkout("consumer-a", 10)
	for _, d := range first.Deliveries {
		fmt.Printf("deliver %s attempt=%d owner=%s\n", d.Message.ID, d.Delivery.Attempt, d.Delivery.ConsumerID)
	}

	failover, err := k.ConsumerDown("consumer-a")
	if err != nil {
		fmt.Println("failover error:", err)
		return
	}
	fmt.Printf("requeued=%v next=%s\n", failover.RequeuedIDs, failover.NextActive)

	second, err := k.Checkout("consumer-b", 10)
	if err != nil {
		fmt.Println("checkout error:", err)
		return
	}
	for _, d := range second.Deliveries {
		fmt.Printf("redeliver %s attempt=%d owner=%s\n", d.Message.ID, d.Delivery.Attempt, d.Delivery.ConsumerID)
	}

	// Output:
	// deliver m1 attempt=1 owner=consumer-a
	// deliver m2 attempt=1 owner=consumer-a
	// requeued=[m1 m2] next=consumer-b
	// redeliver m1 attempt=2 owner=consumer-b
	// redeliver m2 attempt=2 owner=consumer-b
}
