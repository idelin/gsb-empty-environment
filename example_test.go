package jetstream

import (
	"fmt"
	"time"
)

func ExampleConsumer() {
	clock := NewFakeClock(time.Date(2026, 11, 30, 8, 0, 0, 0, time.UTC))
	stream, _ := NewStreamWithClock(StreamConfig{
		Name:     "ORDERS",
		Subjects: []string{"orders.*"},
	}, clock)

	_, _ = stream.AddMsg("orders.created", []byte(`{"id":1}`))
	_, _ = stream.AddMsg("orders.created", []byte(`{"id":2}`))

	consumer, _ := NewConsumer(stream, ConsumerConfig{
		Name:          "billing",
		FilterSubject: "orders.created",
		AckWait:       10 * time.Second,
		MaxAckPending: 1,
		MaxDeliver:    3,
		BackOff:       []time.Duration{time.Second, 5 * time.Second},
	})

	first, _ := consumer.PullNow(PullRequest{Batch: 1})
	fmt.Println(string(first[0].Data), first[0].NumDelivered)
	_ = first[0].Ack()

	second, _ := consumer.PullNow(PullRequest{Batch: 1})
	fmt.Println(string(second[0].Data), second[0].NumDelivered)

	// Output:
	// {"id":1} 1
	// {"id":2} 1
}
