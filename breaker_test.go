package xdsbalancer

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestCircuitBreakerLimitsAndPendingQueue(t *testing.T) {
	breaker := NewCircuitBreaker(CircuitBreakerConfig{MaxRequests: 1, MaxPendingRequests: 1})
	if err := breaker.Acquire(context.Background()); err != nil {
		t.Fatal(err)
	}

	admitted := make(chan error, 1)
	go func() {
		admitted <- breaker.Acquire(context.Background())
	}()

	deadline := time.Now().Add(time.Second)
	for breaker.Stats().Pending != 1 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	if stats := breaker.Stats(); stats.Pending != 1 || stats.Active != 1 {
		t.Fatalf("stats = %+v, want active=1 pending=1", stats)
	}

	if err := breaker.Acquire(context.Background()); !errors.Is(err, ErrTooManyPendingRequests) {
		t.Fatalf("third acquire error = %v, want ErrTooManyPendingRequests", err)
	}

	breaker.Release()
	select {
	case err := <-admitted:
		if err != nil {
			t.Fatalf("pending acquire failed: %v", err)
		}
	case <-time.After(time.Second):
		t.Fatal("pending acquire was not admitted")
	}
	breaker.Release()

	stats := breaker.Stats()
	if stats.Active != 0 || stats.Pending != 0 || stats.Completed != 2 {
		t.Fatalf("final stats = %+v", stats)
	}
}

func TestCircuitBreakerContextCancellation(t *testing.T) {
	breaker := NewCircuitBreaker(CircuitBreakerConfig{MaxRequests: 1, MaxPendingRequests: 1})
	if err := breaker.Acquire(context.Background()); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() { done <- breaker.Acquire(ctx) }()
	deadline := time.Now().Add(time.Second)
	for breaker.Stats().Pending != 1 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("acquire error = %v, want context.Canceled", err)
		}
	case <-time.After(time.Second):
		t.Fatal("acquire did not honor cancellation")
	}
	if stats := breaker.Stats(); stats.Pending != 0 || stats.Active != 1 {
		t.Fatalf("stats after cancel = %+v", stats)
	}
	breaker.Release()
}

func TestCircuitBreakerTryAcquireAndExecute(t *testing.T) {
	breaker := NewCircuitBreaker(CircuitBreakerConfig{MaxRequests: 1})
	if !breaker.TryAcquire() {
		t.Fatal("first TryAcquire failed")
	}
	if breaker.TryAcquire() {
		t.Fatal("second TryAcquire succeeded")
	}
	breaker.Release()
	if err := breaker.Execute(context.Background(), func() error { return nil }); err != nil {
		t.Fatal(err)
	}
	if stats := breaker.Stats(); stats.Active != 0 || stats.Completed != 2 {
		t.Fatalf("stats = %+v", stats)
	}
}

func TestCircuitBreakerCloseWakesPending(t *testing.T) {
	breaker := NewCircuitBreaker(CircuitBreakerConfig{MaxRequests: 1, MaxPendingRequests: 1})
	if err := breaker.Acquire(context.Background()); err != nil {
		t.Fatal(err)
	}
	done := make(chan error, 1)
	go func() {
		done <- breaker.Acquire(context.Background())
	}()
	deadline := time.Now().Add(time.Second)
	for breaker.Stats().Pending != 1 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	breaker.Close()
	select {
	case err := <-done:
		if !errors.Is(err, ErrCircuitBreakerClosed) {
			t.Fatalf("pending acquire error = %v, want ErrCircuitBreakerClosed", err)
		}
	case <-time.After(time.Second):
		t.Fatal("pending acquire was not woken by Close")
	}
	if err := breaker.Acquire(context.Background()); !errors.Is(err, ErrCircuitBreakerClosed) {
		t.Fatalf("post-close acquire error = %v, want ErrCircuitBreakerClosed", err)
	}
	breaker.Release()
	if stats := breaker.Stats(); stats.Active != 0 || stats.Pending != 0 {
		t.Fatalf("stats after close = %+v", stats)
	}
}
