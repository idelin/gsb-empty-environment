package dnstcp

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestCollisionReject(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout:    2 * time.Second,
		CollisionPolicy: CollisionReject,
	})
	defer client.Close()

	q := buildQuery(7, "dup.test.", 1)
	released := make(chan struct{})
	firstErr := make(chan error, 1)
	go func() {
		_, err := client.Exchange(context.Background(), q)
		firstErr <- err
		close(released)
	}()

	waitForInFlight(t, client, 1)

	_, err := client.Exchange(context.Background(), q)
	if !errors.Is(err, ErrCollision) {
		t.Fatalf("want ErrCollision, got %v", err)
	}

	// A different (ID, QNAME, QTYPE) triple is independent and must work.
	other := buildQuery(7, "dup.test.", 28)
	go func() {
		q2, err := srv.readQuery()
		if err != nil {
			return
		}
		k, _ := QuestionKey(q2)
		_ = srv.write(buildReply(k.id, "dup.test.", 28, 7))
	}()
	reply, err := client.Exchange(context.Background(), other)
	if err != nil {
		t.Fatalf("independent exchange: %v", err)
	}
	if id, _ := QueryID(reply); id != 7 || reply[3] != 7 {
		t.Fatalf("independent reply mismatch: id=%d rcode=%d", id, reply[3])
	}

	// Release the original slot; it must still receive its own answer.
	go func() {
		q1, err := srv.readQuery()
		if err != nil {
			return
		}
		k, _ := QuestionKey(q1)
		_ = srv.write(buildReply(k.id, "dup.test.", 1, 9))
	}()

	select {
	case err := <-firstErr:
		if err != nil {
			t.Fatalf("first exchange: %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("first exchange never completed")
	}
	<-released
	if stats := client.Stats(); stats.Collisions < 1 {
		t.Fatalf("collision not counted: %+v", stats)
	}
}

func TestCollisionQueueSerializesReuse(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout:    3 * time.Second,
		CollisionPolicy: CollisionQueue,
	})
	defer client.Close()

	q := buildQuery(8, "queue.test.", 1)
	results := make(chan byte, 2)

	run := func(rcode byte) {
		reply, err := client.Exchange(context.Background(), q)
		if err != nil {
			t.Errorf("queued exchange: %v", err)
			return
		}
		results <- reply[3]
	}

	go run(1)
	waitForInFlight(t, client, 1)
	go run(2)

	// Second caller must be parked behind the first, not sharing a slot.
	time.Sleep(50 * time.Millisecond)
	if got := client.Stats().InFlight; got != 1 {
		t.Fatalf("InFlight=%d, queued caller must not open a second slot", got)
	}

	for round := byte(1); round <= 2; round++ {
		query, err := srv.readQuery()
		if err != nil {
			t.Fatalf("read query: %v", err)
		}
		k, _ := QuestionKey(query)
		if err := srv.write(buildReply(k.id, "queue.test.", 1, round)); err != nil {
			t.Fatalf("write: %v", err)
		}
	}

	seen := map[byte]bool{}
	for i := 0; i < 2; i++ {
		select {
		case r := <-results:
			seen[r] = true
		case <-time.After(3 * time.Second):
			t.Fatal("queued exchanges did not both complete")
		}
	}
	if !seen[1] || !seen[2] {
		t.Fatalf("each queued caller must get its own answer, got %v", seen)
	}
}

func TestPerRequestTimeoutCleansSlot(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout:    150 * time.Millisecond,
		CollisionPolicy: CollisionReject,
	})
	defer client.Close()

	q := buildQuery(9, "slow.test.", 1)

	// Consume the first (timed-out) query up front so the later server
	// read is guaranteed to observe the reuse transaction.
	firstRead := make(chan struct{})
	go func() {
		if _, err := srv.readQuery(); err == nil {
			close(firstRead)
		}
	}()

	_, err := client.Exchange(context.Background(), q)
	if !errors.Is(err, ErrTimeout) {
		t.Fatalf("want ErrTimeout, got %v", err)
	}
	select {
	case <-firstRead:
	case <-time.After(2 * time.Second):
		t.Fatal("server never observed the timed-out query")
	}

	if got := client.Stats().InFlight; got != 0 {
		t.Fatalf("slot leaked after timeout: InFlight=%d", got)
	}

	// The freed key must be reusable immediately without a false collision.
	go func() {
		query, err := srv.readQuery()
		if err != nil {
			return
		}
		k, _ := QuestionKey(query)
		_ = srv.write(buildReply(k.id, "slow.test.", 1, 0))
	}()
	reply, err := client.Exchange(context.Background(), q)
	if err != nil {
		t.Fatalf("reuse after timeout: %v", err)
	}
	if reply[3] != 0 {
		t.Fatalf("unexpected reply payload: %d", reply[3])
	}

	// A late response for the timed-out transaction must be unsolicited.
	_ = srv.write(buildReply(9, "slow.test.", 1, 5))
	waitForUnsolicited(t, client, 1)
}

func TestShortFrameTearsDownConnection(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{QueryTimeout: 2 * time.Second})
	defer client.Close()

	q := buildQuery(10, "bad.test.", 1)
	errCh := make(chan error, 1)
	go func() {
		_, err := client.Exchange(context.Background(), q)
		errCh <- err
	}()
	if _, err := srv.readQuery(); err != nil {
		t.Fatalf("read query: %v", err)
	}

	// Length prefix claims 5 octets: below the 12-octet DNS header minimum.
	if _, err := srv.rawConn().Write([]byte{0x00, 0x05, 1, 2, 3, 4, 5}); err != nil {
		t.Fatalf("write malformed frame: %v", err)
	}

	select {
	case err := <-errCh:
		if !errors.Is(err, ErrShortMessage) {
			t.Fatalf("want ErrShortMessage, got %v", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("Exchange did not fail after malformed frame")
	}

	if _, err := client.Exchange(context.Background(), q); err == nil {
		t.Fatal("expected terminal error on dead multiplexer, got nil")
	}
}

func waitForUnsolicited(t *testing.T, c *Client, want uint64) {
	t.Helper()
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		if c.Stats().UnsolicitedReplies >= want {
			return
		}
		time.Sleep(time.Millisecond)
	}
	t.Fatalf("UnsolicitedReplies never reached %d, stats=%+v", want, c.Stats())
}
