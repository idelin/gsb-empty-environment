package txmsg

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestCommitRetriesAfterCommitEventFault(t *testing.T) {
	store := newFaultStore(t, StateTopic, 1)
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}

	if err := p.Commit(context.Background(), txID); !errors.Is(err, errInjectedFault) {
		t.Fatalf("expected injected fault, got %v", err)
	}
	state, _ := p.State(txID)
	if state != TxPrepared {
		t.Fatalf("failed commit must restore prepared, got %v", state)
	}
	if err := p.Commit(context.Background(), txID); err != nil {
		t.Fatalf("retry commit: %v", err)
	}
	state, _ = p.State(txID)
	if state != TxCommitted {
		t.Fatalf("state = %v", state)
	}
	if recs := targetRecords(t, store.MemoryStore); len(recs) != 1 {
		t.Fatalf("exactly one delivery after fault retry, got %d", len(recs))
	}
}

func TestCommitRetriesAfterDeliveryFault(t *testing.T) {
	store := newFaultStore(t, testTopic, 1)
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}

	if err := p.Commit(context.Background(), txID); !errors.Is(err, errInjectedFault) {
		t.Fatalf("expected delivery fault, got %v", err)
	}
	// The durable commit event exists but delivery marker does not: recovery
	// semantics apply on retry as well.
	if err := p.Commit(context.Background(), txID); err != nil {
		t.Fatalf("retry commit: %v", err)
	}
	if recs := targetRecords(t, store.MemoryStore); len(recs) != 1 {
		t.Fatalf("one delivery expected, got %d", len(recs))
	}
	state, _ := p.State(txID)
	if state != TxCommitted {
		t.Fatalf("state = %v", state)
	}
}

func TestRollbackFaultLeavesPrepared(t *testing.T) {
	store := newFaultStore(t, StateTopic, 1)
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	if err := p.Rollback(context.Background(), txID); !errors.Is(err, errInjectedFault) {
		t.Fatalf("expected fault, got %v", err)
	}
	state, _ := p.State(txID)
	if state != TxPrepared {
		t.Fatalf("failed rollback keeps prepared, got %v", state)
	}
	if err := p.Rollback(context.Background(), txID); err != nil {
		t.Fatalf("retry rollback: %v", err)
	}
	state, _ = p.State(txID)
	if state != TxRolledBack {
		t.Fatalf("state = %v", state)
	}
}
