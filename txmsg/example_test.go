package txmsg_test

import (
	"context"
	"fmt"
	"time"

	"prescreen.local/ps-3c262ae496/txmsg"
)

func Example() {
	store := txmsg.NewMemoryStore()
	_ = store.EnsureTopic("payments", 1)

	producer, err := txmsg.NewProducer(txmsg.ProducerConfig{
		Store:         store,
		CheckTimeout:  time.Second,
		MaxCheckCount: 2,
		CheckBackoff:  100 * time.Millisecond,
		Checker: txmsg.TransactionCheckerFunc(
			func(context.Context, string, txmsg.Message) (txmsg.CheckDecision, error) {
				return txmsg.CheckCommit, nil
			}),
	})
	if err != nil {
		panic(err)
	}
	defer producer.Close()

	txID, err := producer.SendHalf(context.Background(), txmsg.Message{
		Topic: "payments",
		Key:   []byte("invoice-1"),
		Value: []byte(`{"amount":100}`),
	})
	if err != nil {
		panic(err)
	}
	if err := producer.Commit(context.Background(), txID); err != nil {
		panic(err)
	}

	consumer, err := txmsg.NewConsumer(txmsg.ConsumerConfig{
		Store:      store,
		Topic:      "payments",
		Partitions: 1,
		Policy: txmsg.RetryPolicy{
			DelayLadder: []time.Duration{
				100 * time.Millisecond,
				time.Second,
				5 * time.Second,
			},
			MaxAttempts: 4,
		},
	})
	if err != nil {
		panic(err)
	}
	defer consumer.Close()

	delivery, err := consumer.Poll(context.Background())
	if err != nil {
		panic(err)
	}
	fmt.Printf("%s %s\n", delivery.Topic, string(delivery.Value))
	if err := consumer.Ack(context.Background(), delivery); err != nil {
		panic(err)
	}
	off, _ := consumer.CommittedOffset(0)
	fmt.Println("committed offset:", off)

	// Output:
	// payments {"amount":100}
	// committed offset: 1
}
