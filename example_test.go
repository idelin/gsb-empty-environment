package quorum_test

import (
	"fmt"

	quorum "prescreen.local/ps-014b29e6bc"
)

func Example() {
	broker := quorum.NewBroker()
	queue, _ := broker.DeclareQueue(quorum.QueueConfig{
		Name:          "jobs",
		DeliveryLimit: 3,
	})
	_, _ = queue.RegisterConsumer(quorum.ConsumerConfig{
		ID: "worker", Priority: 10, Prefetch: 2,
	})
	_, _ = queue.Publish(quorum.Message{Body: []byte("job-1")})

	deliveries := queue.Dispatch()
	fmt.Println(deliveries[0].ConsumerID, string(deliveries[0].Message.Body))
	// Output: worker job-1
}
