package gcra_test

import (
	"context"
	"errors"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

type roundTripFunc func(*http.Request) (*http.Response, error)

func (f roundTripFunc) RoundTrip(request *http.Request) (*http.Response, error) {
	return f(request)
}

func newInMemoryHTTPClient(handler http.Handler) *gcra.HTTPClient {
	client := gcra.NewHTTPClient("http://in-memory")
	client.Client = &http.Client{
		Transport: roundTripFunc(func(request *http.Request) (*http.Response, error) {
			recorder := httptest.NewRecorder()
			handler.ServeHTTP(recorder, request)
			return recorder.Result(), nil
		}),
	}
	return client
}

func TestHTTPLeaseTransportRoundTripAndNode(t *testing.T) {
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{ShardCount: 2, MaxBatchTokens: 64})
	key := "http-key"
	cfg := gcra.MustConfigFromBurstTokens(10*time.Millisecond, 5)
	if err := coordinator.UpdateConfig(key, cfg, time.Now()); err != nil {
		t.Fatal(err)
	}
	client := newInMemoryHTTPClient(gcra.NewHTTPHandler(coordinator))
	ctx := context.Background()
	now := time.Now()

	lease, err := client.FetchLease(ctx, gcra.FetchRequest{
		NodeID: "http-edge", Key: key, Wanted: 2, Now: now, TTL: 100 * time.Millisecond,
	})
	if err != nil {
		t.Fatalf("HTTP fetch: %v", err)
	}
	if lease.Granted != 2 || lease.State != gcra.LeaseActive {
		t.Fatalf("unexpected HTTP lease: %+v", lease)
	}
	receipt, err := client.ReturnLease(ctx, gcra.ReturnRequest{
		Key: key, LeaseID: lease.ID, Consumed: 1, Now: now.Add(10 * time.Millisecond),
	})
	if err != nil {
		t.Fatalf("HTTP return: %v", err)
	}
	if receipt.ReleasedTokens != 1 || receipt.State != gcra.LeaseReturned {
		t.Fatalf("unexpected receipt: %+v", receipt)
	}

	node := gcra.NewNode("http-node", client, gcra.NodeOptions{
		LeaseTTL:       time.Second,
		MinBatchTokens: 2,
		MaxBatchTokens: 8,
		FallbackConfig: gcra.MustConfig(100*time.Millisecond, 1),
	})
	if err := node.Prefetch(ctx, key, time.Now()); err != nil {
		t.Fatalf("node HTTP prefetch: %v", err)
	}
	result, err := node.Acquire(ctx, key, 1, time.Now())
	if err != nil || !result.Allowed || result.Source != gcra.SourceLease {
		t.Fatalf("node HTTP acquire: result=%+v err=%v", result, err)
	}
}

func TestHTTPClientReconstructsExactRateLimit(t *testing.T) {
	coordinator := gcra.NewCoordinator(gcra.CoordinatorConfig{MaxBatchTokens: 16})
	key := "http-rate"
	cfg := gcra.MustConfigFromBurstTokens(10*time.Millisecond, 1)
	if err := coordinator.UpdateConfig(key, cfg, time.Unix(0, 0)); err != nil {
		t.Fatal(err)
	}
	client := newInMemoryHTTPClient(gcra.NewHTTPHandler(coordinator))
	ctx := context.Background()
	now := time.Unix(0, 0)

	if _, err := client.FetchLease(ctx, gcra.FetchRequest{
		NodeID: "edge", Key: key, Wanted: 1, Now: now,
	}); err != nil {
		t.Fatalf("initial HTTP fetch: %v", err)
	}
	_, err := client.FetchLease(ctx, gcra.FetchRequest{
		NodeID: "edge", Key: key, Wanted: 1, Now: now,
	})
	var rateLimit *gcra.RateLimitError
	if !errors.As(err, &rateLimit) {
		t.Fatalf("expected reconstructed RateLimitError, got %T %v", err, err)
	}
	if rateLimit.Decision.RetryAfter != 10*time.Millisecond {
		t.Fatalf("HTTP RetryAfter = %s, want 10ms", rateLimit.Decision.RetryAfter)
	}
}

func TestHTTPClientTransportFailureIsUnavailable(t *testing.T) {
	client := gcra.NewHTTPClient("http://unavailable")
	client.Client = &http.Client{
		Transport: roundTripFunc(func(*http.Request) (*http.Response, error) {
			return nil, errors.New("dial tcp: socket operation not permitted")
		}),
	}
	_, err := client.FetchLease(context.Background(), gcra.FetchRequest{
		NodeID: "edge", Key: "k", Wanted: 1, Now: time.Now(),
	})
	if !errors.Is(err, gcra.ErrCoordinatorUnavailable) {
		t.Fatalf("transport error = %v, want ErrCoordinatorUnavailable", err)
	}
}
