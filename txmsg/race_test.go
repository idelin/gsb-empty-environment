package txmsg

import (
	"context"
	"fmt"
	"sync"
	"testing"
	"time"
)

func TestRaceConcurrentCommitRollback(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})

	const txCount = 64
	txIDs := make([]string, txCount)
	for i := range txIDs {
		id, err := p.SendHalf(context.Background(), Message{
			Topic: testTopic,
			Value: []byte(fmt.Sprintf("v%d", i)),
		})
		if err != nil {
			t.Fatal(err)
		}
		txIDs[i] = id
	}

	var wg sync.WaitGroup
	for i, id := range txIDs {
		wg.Add(2)
		go func(id string) {
			defer wg.Done()
			_ = p.Commit(context.Background(), id)
		}(id)
		go func(i int, id string) {
			defer wg.Done()
			if i%2 == 0 {
				_ = p.Rollback(context.Background(), id)
			} else {
				_ = p.Commit(context.Background(), id)
			}
		}(i, id)
	}
	wg.Wait()

	var committed, rolled int
	for _, id := range txIDs {
		state, err := p.State(id)
		if err != nil {
			t.Fatal(err)
		}
		switch state {
		case TxCommitted:
			committed++
		case TxRolledBack:
			rolled++
		default:
			t.Fatalf("transaction %s ended in non-terminal state %v", id, state)
		}
	}
	if committed+rolled != txCount {
		t.Fatalf("terminal conservation broken: %d committed, %d rolled", committed, rolled)
	}
	recs := targetRecords(t, store)
	if len(recs) != committed {
		t.Fatalf("exactly one delivery per committed tx: deliveries=%d committed=%d",
			len(recs), committed)
	}

	// Restart over the same store: no duplicate delivery and every state is
	// reconstructed.
	p2, err := NewProducer(ProducerConfig{Store: store, CheckTimeout: time.Minute})
	if err != nil {
		t.Fatal(err)
	}
	for _, id := range txIDs {
		if _, err := p2.State(id); err != nil {
			t.Fatalf("recovery lost transaction %s: %v", id, err)
		}
	}
	if got := targetRecords(t, store); len(got) != committed {
		t.Fatalf("recovery duplicated deliveries: %d vs %d", len(got), committed)
	}
}

func TestRaceConsumerAckNackAndPoll(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	seedRecords(t, store, 200)
	c, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Millisecond, 5 * time.Millisecond},
			MaxAttempts: 3,
		},
		Clock: NewRealClock(),
	})
	if err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	var dlqCount int64
	var mu sync.Mutex
	acked := make(map[int64]bool)
	deadLettered := make(map[int64]bool)

	wg.Add(3)
	go func() {
		defer wg.Done()
		for i := 0; i < 500; i++ {
			if _, err := c.Poll(context.Background()); err != nil {
				return
			}
			time.Sleep(time.Microsecond)
		}
	}()

	process := func() {
		defer wg.Done()
		for i := 0; i < 400; i++ {
			d, err := c.Poll(context.Background())
			if err != nil || d == nil {
				time.Sleep(time.Microsecond)
				continue
			}
			mu.Lock()
			if d.Offset%7 == 0 && d.Attempt < c.cfg.Policy.MaxAttempts {
				_ = c.Nack(context.Background(), d, "transient")
			} else if d.Offset%7 == 0 {
				_ = c.Nack(context.Background(), d, "permanent")
			} else {
				if err := c.Ack(context.Background(), d); err == nil {
					acked[d.Offset] = true
				}
			}
			mu.Unlock()
		}
	}
	go process()
	go process()
	wg.Wait()

	dlq, err := ReadDLQ(store)
	if err != nil {
		t.Fatal(err)
	}
	dlqCount = int64(len(dlq))
	off, _ := c.CommittedOffset(0)
	seen := make(map[int64]int)
	for _, m := range dlq {
		seen[m.OriginalOffset]++
		deadLettered[m.OriginalOffset] = true
		if seen[m.OriginalOffset] > 1 {
			t.Fatalf("offset %d dead-lettered more than once", m.OriginalOffset)
		}
	}

	// The watermark must equal the count of fully settled offsets with no
	// gap: every smaller offset is either acknowledged or in the DLQ, and no
	// offset is both.
	for offset := int64(0); offset < off; offset++ {
		if acked[offset] == deadLettered[offset] {
			t.Fatalf("offset %d not settled exactly once (ack=%v dlq=%v)",
				offset, acked[offset], deadLettered[offset])
		}
	}
	for offset := range acked {
		if deadLettered[offset] {
			t.Fatalf("offset %d both acknowledged and dead-lettered", offset)
		}
	}
	if off > int64(len(acked))+dlqCount {
		t.Fatalf("watermark %d exceeds settled count ack=%d dlq=%d",
			off, len(acked), dlqCount)
	}
	for _, m := range dlq {
		if m.Attempts != c.cfg.Policy.MaxAttempts ||
			m.OriginalTopic != testTopic || m.OriginalPartition != 0 {
			t.Fatalf("DLQ record metadata wrong: %+v", m)
		}
	}
}

func TestEndToEndTransactionThenConsume(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	clock := NewFakeClock(time.Now())
	producer, err := NewProducer(ProducerConfig{
		Store:        store,
		Clock:        clock,
		CheckTimeout: time.Minute,
	})
	if err != nil {
		t.Fatal(err)
	}

	var ids []string
	for i := 0; i < 5; i++ {
		id, err := producer.SendHalf(context.Background(), Message{
			Topic: testTopic,
			Value: []byte(fmt.Sprintf("order-%d", i)),
		})
		if err != nil {
			t.Fatal(err)
		}
		ids = append(ids, id)
	}
	rollbackID := ids[0]
	if err := producer.Rollback(context.Background(), rollbackID); err != nil {
		t.Fatal(err)
	}
	for _, id := range ids[1:] {
		if err := producer.Commit(context.Background(), id); err != nil {
			t.Fatal(err)
		}
	}

	consumer, err := NewConsumer(ConsumerConfig{
		Store:      store,
		Topic:      testTopic,
		Partitions: 1,
		Policy: RetryPolicy{
			DelayLadder: []time.Duration{time.Second},
			MaxAttempts: 2,
		},
		Clock: clock,
	})
	if err != nil {
		t.Fatal(err)
	}

	var got []string
	for {
		d, err := consumer.Poll(context.Background())
		if err != nil {
			t.Fatal(err)
		}
		if d == nil {
			break
		}
		got = append(got, string(d.Value))
		if err := consumer.Ack(context.Background(), d); err != nil {
			t.Fatal(err)
		}
	}
	if len(got) != 4 {
		t.Fatalf("rolled-back half message must never be consumed, got %v", got)
	}
	off, _ := consumer.CommittedOffset(0)
	if off != 4 {
		t.Fatalf("committed watermark = %d", off)
	}
}
