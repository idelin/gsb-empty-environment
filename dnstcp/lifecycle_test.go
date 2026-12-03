package dnstcp

import (
	"context"
	"errors"
	"testing"
	"time"
)

func TestKeepaliveNegotiationRearmsIdleTimer(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout: 2 * time.Second,
		IdleTimeout:  10 * time.Second,
	})
	defer client.Close()

	query := buildQuery(11, "ka-negotiate.test.", 1)
	go func() {
		q, err := srv.readQuery()
		if err != nil {
			return
		}
		k, _ := QuestionKey(q)
		reply := buildReply(k.id, "ka-negotiate.test.", 1, 0)
		reply = AppendOPT(reply, KeepaliveOPT(4096, 800*time.Millisecond))
		_ = srv.write(reply)
	}()

	reply, err := client.Exchange(context.Background(), query)
	if err != nil {
		t.Fatalf("Exchange: %v", err)
	}
	ka, err := FindKeepalive(reply)
	if err != nil || !ka.Present || !ka.HasTimeout || ka.Duration() != 800*time.Millisecond {
		t.Fatalf("keepalive option missing: %+v err=%v", ka, err)
	}

	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		stats := client.Stats()
		if stats.KeepaliveUpdates >= 1 && stats.NegotiatedIdle == 800*time.Millisecond {
			break
		}
		time.Sleep(time.Millisecond)
	}
	stats := client.Stats()
	if stats.KeepaliveUpdates < 1 || stats.NegotiatedIdle != 800*time.Millisecond {
		t.Fatalf("negotiation not applied: %+v", stats)
	}

	// With zero in-flight slots the negotiated 800 ms idle timer must fire.
	// Do not issue new requests while waiting: each would reset the timer.
	time.Sleep(1500 * time.Millisecond)
	if _, err := client.Exchange(context.Background(), query); err == nil {
		t.Fatal("negotiated idle timer did not close the connection")
	}
}

func TestGracefulShutdownDrainsInFlight(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout: 5 * time.Second,
		DrainTimeout: 3 * time.Second,
	})
	defer client.Close()

	query := buildQuery(12, "drain.test.", 1)
	done := make(chan error, 1)
	go func() {
		_, err := client.Exchange(context.Background(), query)
		done <- err
	}()
	waitForInFlight(t, client, 1)

	shutdownErr := make(chan error, 1)
	go func() { shutdownErr <- client.Shutdown(context.Background()) }()

	// Half-close: no new writes, but the server must still be able to reply.
	time.Sleep(100 * time.Millisecond)
	select {
	case <-done:
		t.Fatal("Exchange must stay alive while the drain is pending")
	default:
	}

	go func() {
		q, err := srv.readQuery()
		if err != nil {
			return
		}
		time.Sleep(200 * time.Millisecond)
		k, _ := QuestionKey(q)
		_ = srv.write(buildReply(k.id, "drain.test.", 1, 0))
	}()

	select {
	case err := <-done:
		if err != nil {
			t.Fatalf("drained Exchange failed: %v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("in-flight Exchange did not finish during drain")
	}

	select {
	case err := <-shutdownErr:
		if err != nil {
			t.Fatalf("Shutdown after clean drain: %v", err)
		}
	case <-time.After(3 * time.Second):
		t.Fatal("Shutdown never returned")
	}

	if _, err := client.Exchange(context.Background(), query); !errors.Is(err, ErrClosed) {
		t.Fatalf("want ErrClosed after shutdown, got %v", err)
	}
}

func TestGracefulShutdownTimesOutWhenServerStalls(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{
		QueryTimeout: 5 * time.Second,
		DrainTimeout: 200 * time.Millisecond,
	})
	defer client.Close()

	go func() {
		_, _ = client.Exchange(context.Background(), buildQuery(13, "stall.test.", 1))
	}()
	waitForInFlight(t, client, 1)

	// The server never answers; drain budget must expire and force teardown.
	err := client.Shutdown(context.Background())
	if !errors.Is(err, ErrTimeout) {
		t.Fatalf("want ErrTimeout drain result, got %v", err)
	}
}

func TestServerFINFailsInFlight(t *testing.T) {
	srv := startTestServerAsync(t)
	defer srv.close()

	client := srv.client(t, Config{QueryTimeout: 5 * time.Second})
	defer client.Close()

	errCh := make(chan error, 1)
	go func() {
		_, err := client.Exchange(context.Background(), buildQuery(14, "fin.test.", 1))
		errCh <- err
	}()
	waitForInFlight(t, client, 1)

	if _, err := srv.readQuery(); err != nil {
		t.Fatalf("read: %v", err)
	}
	srv.close()

	select {
	case err := <-errCh:
		if err == nil {
			t.Fatal("expected error after server FIN/RST")
		}
	case <-time.After(3 * time.Second):
		t.Fatal("in-flight Exchange never unblocked on server FIN")
	}
}
