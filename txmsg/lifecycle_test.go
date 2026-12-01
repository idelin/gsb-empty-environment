package txmsg

import (
	"context"
	"testing"
	"time"
)

func TestConsumerStartCloseLifecycle(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 1)
	c, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Millisecond},
			MaxAttempts: 2,
		},
		SchedulerInterval: time.Millisecond,
	})
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	c.Start(ctx)

	d, err := c.Poll(ctx)
	if err != nil || d == nil {
		t.Fatalf("poll: %+v err=%v", d, err)
	}
	if err := c.Nack(ctx, d, "retry"); err != nil {
		t.Fatal(err)
	}

	done := make(chan struct{})
	go func() {
		c.Close()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(2 * time.Second):
		t.Fatal("Close must wait for the scheduler loop to exit")
	}
}

func TestConsumerCloseWithoutStart(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	c := newTestConsumer(t, store, RetryPolicy{
		DelayLadder: []time.Duration{time.Second},
		MaxAttempts: 2,
	})
	done := make(chan struct{})
	go func() {
		c.Close()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("Close without Start must return immediately")
	}
}
