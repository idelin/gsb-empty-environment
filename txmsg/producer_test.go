package txmsg

import (
	"context"
	"errors"
	"sync"
	"sync/atomic"
	"testing"
	"time"
)

const testTopic = "orders"

func newTestProducer(t *testing.T, cfg ProducerConfig) *Producer {
	t.Helper()
	if cfg.Store == nil {
		cfg.Store = newTestStore(t, map[string]int{testTopic: 1})
	}
	if cfg.CheckTimeout == 0 {
		cfg.CheckTimeout = time.Minute
	}
	p, err := NewProducer(cfg)
	if err != nil {
		t.Fatalf("new producer: %v", err)
	}
	t.Cleanup(p.Close)
	return p
}

func targetRecords(t *testing.T, store *MemoryStore) []Record {
	t.Helper()
	recs, err := readAll(store, testTopic, 0)
	if err != nil {
		t.Fatal(err)
	}
	return recs
}

func TestSendHalfIsInvisible(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})

	txID, err := p.SendHalf(context.Background(), Message{
		Topic:   testTopic,
		Key:     []byte("k"),
		Value:   []byte("payload"),
		Headers: []Header{{Key: "app", Value: []byte("v")}},
	})
	if err != nil {
		t.Fatal(err)
	}
	if len(txID) != 36 {
		t.Fatalf("txID should be canonical UUID, got %q", txID)
	}
	if got := targetRecords(t, store); len(got) != 0 {
		t.Fatalf("half message leaked into target topic: %+v", got)
	}
	halves, _ := readAll(store, HalfTopic, 0)
	if len(halves) != 1 {
		t.Fatalf("half log should hold one record, got %d", len(halves))
	}
	msg, storedID, ok := halfRecordToMessage(halves[0])
	if !ok || storedID != txID || msg.Topic != testTopic ||
		string(msg.Value) != "payload" || len(msg.Headers) != 1 {
		t.Fatalf("half record round trip failed: %+v %q %v", msg, storedID, ok)
	}
}

func TestCommitDeliversExactlyOnce(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})

	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		if err := p.Commit(context.Background(), txID); err != nil {
			t.Fatalf("commit %d: %v", i, err)
		}
	}
	state, err := p.State(txID)
	if err != nil || state != TxCommitted {
		t.Fatalf("state=%v err=%v", state, err)
	}
	recs := targetRecords(t, store)
	if len(recs) != 1 || string(recs[0].Value) != "v" {
		t.Fatalf("exactly one target record expected, got %+v", recs)
	}
	if err := p.Rollback(context.Background(), txID); !errors.Is(err, ErrTransactionCommitted) {
		t.Fatalf("rollback after commit should fail, got %v", err)
	}
}

func TestRollbackWritesTombstone(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})

	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	if err := p.Rollback(context.Background(), txID); err != nil {
		t.Fatal(err)
	}
	if err := p.Rollback(context.Background(), txID); err != nil {
		t.Fatalf("idempotent rollback: %v", err)
	}
	if got := targetRecords(t, store); len(got) != 0 {
		t.Fatalf("rolled-back message must never reach target: %+v", got)
	}
	state, _ := p.State(txID)
	if state != TxRolledBack {
		t.Fatalf("state = %v", state)
	}
	if err := p.Commit(context.Background(), txID); !errors.Is(err, ErrTransactionRolledBack) {
		t.Fatalf("commit after rollback should fail, got %v", err)
	}
	events, _ := readAll(store, StateTopic, 0)
	if len(events) != 1 {
		t.Fatalf("one tombstone event expected, got %d", len(events))
	}
	env, err := decodeEnvelope(events[0].Value)
	if err != nil || env.kind != stateRollback {
		t.Fatalf("tombstone decode failed: %+v %v", env, err)
	}
}

type scriptedChecker struct {
	mu        sync.Mutex
	decisions []CheckDecision
	calls     int32
}

func (s *scriptedChecker) Check(_ context.Context, _ string, _ Message) (CheckDecision, error) {
	n := atomic.AddInt32(&s.calls, 1)
	s.mu.Lock()
	defer s.mu.Unlock()
	idx := int(n) - 1
	if idx >= len(s.decisions) {
		return CheckUnknown, nil
	}
	return s.decisions[idx], nil
}

func (s *scriptedChecker) callCount() int { return int(atomic.LoadInt32(&s.calls)) }

func TestTransactionCheckUnknownThenCommit(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	clock := NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	checker := &scriptedChecker{decisions: []CheckDecision{CheckUnknown, CheckCommit}}
	p := newTestProducer(t, ProducerConfig{
		Store:         store,
		Clock:         clock,
		Checker:       checker,
		CheckTimeout:  10 * time.Second,
		CheckBackoff:  5 * time.Second,
		MaxCheckCount: 3,
	})

	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}

	if err := p.RunChecks(context.Background()); err != nil {
		t.Fatal(err)
	}
	if checker.callCount() != 0 {
		t.Fatal("check must not run before timeout")
	}
	clock.Advance(10 * time.Second)
	if err := p.RunChecks(context.Background()); err != nil {
		t.Fatal(err)
	}
	if checker.callCount() != 1 {
		t.Fatalf("first check expected, calls=%d", checker.callCount())
	}
	state, _ := p.State(txID)
	if state != TxPrepared {
		t.Fatalf("unknown keeps prepared, got %v", state)
	}

	clock.Advance(4 * time.Second)
	_ = p.RunChecks(context.Background())
	if checker.callCount() != 1 {
		t.Fatal("back-off must delay the second check")
	}
	clock.Advance(time.Second)
	if err := p.RunChecks(context.Background()); err != nil {
		t.Fatal(err)
	}
	if checker.callCount() != 2 {
		t.Fatalf("second check expected, calls=%d", checker.callCount())
	}
	state, _ = p.State(txID)
	if state != TxCommitted {
		t.Fatalf("checker commit should terminate tx, got %v", state)
	}
	if recs := targetRecords(t, store); len(recs) != 1 {
		t.Fatalf("one delivery expected, got %d", len(recs))
	}
}

func TestTransactionCheckExhaustionAutoRollback(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	clock := NewFakeClock(time.Now())
	checker := &scriptedChecker{decisions: []CheckDecision{CheckUnknown, CheckUnknown}}
	p := newTestProducer(t, ProducerConfig{
		Store:         store,
		Clock:         clock,
		Checker:       checker,
		CheckTimeout:  time.Second,
		CheckBackoff:  time.Second,
		MaxCheckCount: 2,
	})

	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	for i := 0; i < 3; i++ {
		clock.Advance(time.Minute)
		if err := p.RunChecks(context.Background()); err != nil {
			t.Fatal(err)
		}
	}
	if checker.callCount() != 2 {
		t.Fatalf("exactly %d checks expected, got %d", 2, checker.callCount())
	}
	state, _ := p.State(txID)
	if state != TxRolledBack {
		t.Fatalf("exhaustion must auto-rollback, got %v", state)
	}
	if got := targetRecords(t, store); len(got) != 0 {
		t.Fatalf("auto-rollback must not deliver, got %d", len(got))
	}
	checks, _ := p.CheckCount(txID)
	if checks != 3 {
		t.Fatalf("check count should record final auto-rollback pass, got %d", checks)
	}
}

func TestCheckerRollbackDecision(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	clock := NewFakeClock(time.Now())
	checker := &scriptedChecker{decisions: []CheckDecision{CheckRollback}}
	p := newTestProducer(t, ProducerConfig{
		Store:         store,
		Clock:         clock,
		Checker:       checker,
		CheckTimeout:  time.Second,
		MaxCheckCount: 3,
	})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(time.Second)
	if err := p.RunChecks(context.Background()); err != nil {
		t.Fatal(err)
	}
	state, _ := p.State(txID)
	if state != TxRolledBack {
		t.Fatalf("checker rollback: %v", state)
	}
}

func TestConcurrentCommitAndCheckerRace(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	clock := NewFakeClock(time.Now())
	release := make(chan struct{})
	var started int32
	checker := TransactionCheckerFunc(func(context.Context, string, Message) (CheckDecision, error) {
		atomic.StoreInt32(&started, 1)
		<-release
		return CheckRollback, nil
	})
	p := newTestProducer(t, ProducerConfig{
		Store:         store,
		Clock:         clock,
		Checker:       checker,
		CheckTimeout:  time.Second,
		MaxCheckCount: 1,
	})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	clock.Advance(time.Second)

	checkDone := make(chan error, 1)
	go func() { checkDone <- p.RunChecks(context.Background()) }()
	for atomic.LoadInt32(&started) == 0 {
		time.Sleep(time.Millisecond)
	}

	commitErr := p.Commit(context.Background(), txID)
	close(release)
	if err := <-checkDone; err != nil {
		t.Fatal(err)
	}
	if commitErr != nil {
		t.Fatalf("commit: %v", commitErr)
	}
	state, _ := p.State(txID)
	if state != TxCommitted {
		t.Fatalf("durable commit must win over late checker rollback, got %v", state)
	}
	if recs := targetRecords(t, store); len(recs) != 1 {
		t.Fatalf("exactly-once delivery violated: %d records", len(recs))
	}
}

func TestConcurrentCommitsDeduplicate(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p := newTestProducer(t, ProducerConfig{Store: store, CheckTimeout: time.Minute})
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}

	const n = 32
	var wg sync.WaitGroup
	errs := make([]error, n)
	wg.Add(n)
	for i := 0; i < n; i++ {
		go func(i int) {
			defer wg.Done()
			errs[i] = p.Commit(context.Background(), txID)
		}(i)
	}
	wg.Wait()
	for i, err := range errs {
		if err != nil {
			t.Fatalf("commit %d failed: %v", i, err)
		}
	}
	if recs := targetRecords(t, store); len(recs) != 1 {
		t.Fatalf("dedupe failed, %d deliveries", len(recs))
	}
}

func TestCommitUnknownTransaction(t *testing.T) {
	p := newTestProducer(t, ProducerConfig{CheckTimeout: time.Minute})
	if _, err := p.SendHalf(context.Background(), Message{Topic: ""}); !errors.Is(err, ErrInvalidMessage) {
		t.Fatalf("expected invalid message, got %v", err)
	}
	if err := p.Commit(context.Background(), "missing"); !errors.Is(err, ErrUnknownTransaction) {
		t.Fatalf("expected unknown tx, got %v", err)
	}
	if err := p.Rollback(context.Background(), "missing"); !errors.Is(err, ErrUnknownTransaction) {
		t.Fatalf("expected unknown tx, got %v", err)
	}
}

func TestProducerRecoveryResumesCommit(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	p, err := NewProducer(ProducerConfig{Store: store, CheckTimeout: time.Minute})
	if err != nil {
		t.Fatal(err)
	}
	txID, err := p.SendHalf(context.Background(), Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	// Simulate a crash after the durable commit event but before delivery by
	// invoking the same append sequence deliverCommit starts with.
	entry := p.entries[txID]
	if _, err := store.Append(StateTopic, 0, []Record{{
		Key:   []byte(txID),
		Value: encodeEnvelope(stateCommit, txID, encodeInt64(entry.halfOffset)),
	}}); err != nil {
		t.Fatal(err)
	}

	p2, err := NewProducer(ProducerConfig{Store: store, CheckTimeout: time.Minute})
	if err != nil {
		t.Fatal(err)
	}
	state, err := p2.State(txID)
	if err != nil {
		t.Fatal(err)
	}
	if state != TxCommitted {
		t.Fatalf("recovery must resume committing, got %v", state)
	}
	if recs := targetRecords(t, store); len(recs) != 1 {
		t.Fatalf("recovery must finish delivery once, got %d", len(recs))
	}

	p3, err := NewProducer(ProducerConfig{Store: store, CheckTimeout: time.Minute})
	if err != nil {
		t.Fatal(err)
	}
	state, _ = p3.State(txID)
	if state != TxCommitted || len(targetRecords(t, store)) != 1 {
		t.Fatal("second recovery must not re-deliver")
	}
}

func TestProducerBackgroundLoop(t *testing.T) {
	store := newTestStore(t, map[string]int{testTopic: 1})
	checker := &scriptedChecker{decisions: []CheckDecision{CheckRollback}}
	p, err := NewProducer(ProducerConfig{
		Store:             store,
		Checker:           checker,
		CheckTimeout:      5 * time.Millisecond,
		CheckBackoff:      time.Millisecond,
		MaxCheckCount:     1,
		SchedulerInterval: time.Millisecond,
	})
	if err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	txID, err := p.SendHalf(ctx, Message{Topic: testTopic, Value: []byte("v")})
	if err != nil {
		t.Fatal(err)
	}
	p.Start(ctx)

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		state, _ := p.State(txID)
		if state == TxRolledBack {
			p.Close()
			return
		}
		time.Sleep(2 * time.Millisecond)
	}
	t.Fatal("background loop did not roll back the timed-out transaction")
}

func TestProducerCloseWithoutStartDoesNotBlock(t *testing.T) {
	p := newTestProducer(t, ProducerConfig{CheckTimeout: time.Minute})
	done := make(chan struct{})
	go func() {
		p.Close()
		close(done)
	}()
	select {
	case <-done:
	case <-time.After(time.Second):
		t.Fatal("Close without Start must not wait for a loop")
	}
}
