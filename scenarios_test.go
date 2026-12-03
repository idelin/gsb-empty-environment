package happyeyeballs_test

import (
	"context"
	"errors"
	"io"
	"net"
	"strings"
	"syscall"
	"testing"
	"time"

	he "prescreen.local/ps-62a2678b6a"
)

// listenLoopback creates a loopback listener, skipping the test when the
// sandbox/container denies socket creation (the fake-based scenario tests
// cover the engine logic without real sockets).
func listenLoopback(t *testing.T) net.Listener {
	t.Helper()
	listener, err := net.Listen("tcp", "127.0.0.1:0")
	if err != nil {
		if errors.Is(err, syscall.EPERM) || strings.Contains(err.Error(), "operation not permitted") {
			t.Skipf("real socket creation is blocked in this environment: %v", err)
		}
		t.Fatalf("listen tcp 127.0.0.1:0: %v", err)
	}
	return listener
}

// TestScenario_IPv6BlackholeTimeoutFailover proves that a black-holed IPv6
// first attempt does not stall first byte: the fixed Connection Attempt
// Delay launches the IPv4 candidate, its success cancels the IPv6 attempt,
// and the winning connection is usable.
func TestScenario_IPv6BlackholeTimeoutFailover(t *testing.T) {
	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
	resolver.aIPs = []net.IP{parseIP("198.51.100.1")}

	dialer := newFakeDialer()
	v6Addr := "[2001:db8::1]:443"
	v4Addr := "198.51.100.1:443"

	v6Canceled := make(chan struct{})
	dialer.handlers[v6Addr] = func(ctx context.Context, call *dialCall) (net.Conn, error) {
		// Simulate an implicit IPv6 black-hole route: the SYN never gets a
		// response, so the attempt blocks until the race is canceled.
		<-ctx.Done()
		close(v6Canceled)
		return nil, ctx.Err()
	}

	pipeServer, pipeClient := net.Pipe()
	defer pipeServer.Close()
	dialer.handlers[v4Addr] = func(context.Context, *dialCall) (net.Conn, error) {
		return pipeClient, nil
	}

	engine := he.New(
		he.WithResolver(resolver),
		he.WithDialer(dialer),
		he.WithResolutionDelay(20*time.Millisecond),
		he.WithConnectionAttemptDelay(40*time.Millisecond),
		he.WithAttemptDelayBounds(time.Millisecond, 5*time.Second),
	)

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	start := time.Now()
	conn, err := engine.DialContext(ctx, "tcp", "blackhole.example:443")
	elapsed := time.Since(start)
	if err != nil {
		t.Fatalf("DialContext returned error: %v", err)
	}
	defer conn.Close()
	if conn != pipeClient {
		t.Fatal("returned connection is not the winning IPv4 pipe")
	}

	calls := dialer.snapshot()
	if len(calls) != 2 {
		t.Fatalf("expected 2 dial calls, got %d: %+v", len(calls), calls)
	}
	if calls[0].Addr != v6Addr || calls[1].Addr != v4Addr {
		t.Fatalf("dial order = %s then %s; want %s then %s", calls[0].Addr, calls[1].Addr, v6Addr, v4Addr)
	}
	if gap := calls[1].Start.Sub(calls[0].Start); gap < 25*time.Millisecond {
		t.Fatalf("IPv4 launched only %v after IPv6; Connection Attempt Delay not honored", gap)
	}
	if elapsed > 1500*time.Millisecond {
		t.Fatalf("black-hole failover took %v; expected low-latency switch", elapsed)
	}

	payload := []byte("failover-ok")
	go func() { _, _ = pipeServer.Write(payload) }()
	_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	buf := make([]byte, len(payload))
	if _, err := io.ReadFull(conn, buf); err != nil {
		t.Fatalf("reading from winning connection: %v", err)
	}
	if string(buf) != string(payload) {
		t.Fatalf("winner payload = %q, want %q", buf, payload)
	}

	select {
	case <-v6Canceled:
	case <-time.After(2 * time.Second):
		t.Fatal("black-hole IPv6 attempt was not canceled after IPv4 success")
	}
}

// TestScenario_LateAAAA_RushSuppression verifies the Resolution Delay gate:
// when A answers first and AAAA is skewed but arrives inside the window, the
// engine waits, orders IPv6 first, and never rushes IPv4. A second case
// proves the wait is bounded and falls back to A once the window expires.
func TestScenario_LateAAAA_RushSuppression(t *testing.T) {
	t.Run("AAAA arrives inside resolution window", func(t *testing.T) {
		resolver := newScriptedResolver()
		resolver.aIPs = []net.IP{parseIP("198.51.100.1")}
		resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
		resolver.aaaaDelay = 45 * time.Millisecond

		dialer := newFakeDialer()
		dialer.fallback = func(context.Context, *dialCall) (net.Conn, error) {
			return newFakeConn(), nil
		}

		engine := he.New(
			he.WithResolver(resolver),
			he.WithDialer(dialer),
			he.WithResolutionDelay(150*time.Millisecond),
			he.WithConnectionAttemptDelay(5*time.Second),
			he.WithAttemptDelayBounds(time.Millisecond, 30*time.Second),
		)

		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()

		start := time.Now()
		conn, err := engine.DialContext(ctx, "tcp", "skew.example:443")
		elapsed := time.Since(start)
		if err != nil {
			t.Fatalf("DialContext: %v", err)
		}
		defer conn.Close()

		if gap := resolver.startGap(); gap < 0 || gap > 50*time.Millisecond {
			t.Fatalf("A/AAAA queries not issued concurrently (start gap=%v)", gap)
		}

		calls := dialer.snapshot()
		if len(calls) != 1 {
			t.Fatalf("expected exactly one dial (IPv6 winner), got %d: %+v", len(calls), calls)
		}
		if calls[0].Addr != "[2001:db8::1]:443" {
			t.Fatalf("first/only dial = %s; want late AAAA IPv6 candidate", calls[0].Addr)
		}
		if firstDial := calls[0].Start.Sub(start); firstDial < 35*time.Millisecond {
			t.Fatalf("IPv6 dial started after %v; engine did not wait for skewed AAAA (~45ms)", firstDial)
		}
		if elapsed < 40*time.Millisecond || elapsed > 500*time.Millisecond {
			t.Fatalf("elapsed=%v outside the expected AAAA-wait range", elapsed)
		}
	})

	t.Run("AAAA beyond resolution window falls back to A", func(t *testing.T) {
		resolver := newScriptedResolver()
		resolver.aIPs = []net.IP{parseIP("198.51.100.1")}
		resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
		resolver.aaaaDelay = 400 * time.Millisecond

		dialer := newFakeDialer()
		dialer.fallback = func(context.Context, *dialCall) (net.Conn, error) {
			return newFakeConn(), nil
		}

		engine := he.New(
			he.WithResolver(resolver),
			he.WithDialer(dialer),
			he.WithResolutionDelay(60*time.Millisecond),
			he.WithConnectionAttemptDelay(5*time.Second),
			he.WithAttemptDelayBounds(time.Millisecond, 30*time.Second),
		)

		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		defer cancel()

		start := time.Now()
		conn, err := engine.DialContext(ctx, "tcp", "skew-fallback.example:443")
		elapsed := time.Since(start)
		if err != nil {
			t.Fatalf("DialContext: %v", err)
		}
		defer conn.Close()

		calls := dialer.snapshot()
		if len(calls) != 1 || calls[0].Addr != "198.51.100.1:443" {
			t.Fatalf("expected single immediate IPv4 dial after gate, got %+v", calls)
		}
		if elapsed > 250*time.Millisecond {
			t.Fatalf("engine waited %v for AAAA beyond Resolution Delay", elapsed)
		}
		if elapsed < 40*time.Millisecond {
			t.Fatalf("elapsed %v is too short; Resolution Delay gate was skipped", elapsed)
		}
		if err := resolver.aaaaErrEventually(time.Second); !errors.Is(err, context.Canceled) {
			t.Fatalf("outstanding AAAA query should be canceled after gate, got %v", err)
		}
	})
}

// TestScenario_ConcurrentCancelReclamation launches many interleaved
// attempts, lets the first candidate win only after several others are in
// flight, and verifies cancellation plus closure of every loser handle.
func TestScenario_ConcurrentCancelReclamation(t *testing.T) {
	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{
		parseIP("2001:db8::1"), parseIP("2001:db8::2"), parseIP("2001:db8::3"),
	}
	resolver.aIPs = []net.IP{
		parseIP("198.51.100.1"), parseIP("198.51.100.2"), parseIP("198.51.100.3"),
	}

	dialer := newFakeDialer()
	proceedWinner := make(chan struct{})
	winnerConn := newFakeConn()
	loserReady := make(chan *fakeConn, 16)

	winnerAddr := "[2001:db8::1]:443"
	dialer.handlers[winnerAddr] = func(ctx context.Context, call *dialCall) (net.Conn, error) {
		select {
		case <-proceedWinner:
			return winnerConn, nil
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}

	dialer.fallback = func(ctx context.Context, call *dialCall) (net.Conn, error) {
		// In-flight loser: blocked like a slow/black-holed SYN. When the race
		// cancels it, a (misbehaving or late) dialer still produces a handle;
		// the engine must close it rather than leak the FD.
		<-ctx.Done()
		loserConn := newFakeConn()
		loserReady <- loserConn
		return loserConn, nil
	}

	engine := he.New(
		he.WithResolver(resolver),
		he.WithDialer(dialer),
		he.WithResolutionDelay(10*time.Millisecond),
		he.WithConnectionAttemptDelay(12*time.Millisecond),
		he.WithAttemptDelayBounds(time.Millisecond, 30*time.Second),
		he.WithMaxConsecutiveSameFamily(1),
	)

	ctx, cancel := context.WithTimeout(context.Background(), 10*time.Second)
	defer cancel()

	go func() {
		if !waitForStarts(dialer, 4, 2*time.Second) {
			t.Error("timed out waiting for concurrent attempts to launch")
		}
		close(proceedWinner)
	}()

	conn, err := engine.DialContext(ctx, "tcp", "mesh.example:443")
	if err != nil {
		t.Fatalf("DialContext: %v", err)
	}
	winner, ok := conn.(*fakeConn)
	if !ok || winner != winnerConn {
		t.Fatalf("returned conn is not the designated winner: %T", conn)
	}
	defer conn.Close()

	// At least three loser handles existed concurrently; each must be closed.
	reclaimed := 0
	deadline := time.Now().Add(2 * time.Second)
	for reclaimed < 3 && time.Now().Before(deadline) {
		select {
		case loser := <-loserReady:
			select {
			case <-loser.closed:
				reclaimed++
			case <-time.After(time.Second):
				t.Errorf("loser handle %p was never closed", loser)
			}
		case <-time.After(50 * time.Millisecond):
		}
	}
	if reclaimed < 3 {
		t.Fatalf("only %d loser handles reclaimed, want >= 3", reclaimed)
	}

	// Drain any additional late loser handles and verify they are reclaimed too.
	drainDeadline := time.Now().Add(300 * time.Millisecond)
	for time.Now().Before(drainDeadline) {
		select {
		case loser := <-loserReady:
			select {
			case <-loser.closed:
			case <-time.After(time.Second):
				t.Errorf("additional loser handle %p was never closed", loser)
			}
		case <-time.After(20 * time.Millisecond):
		}
	}

	if !dialer.waitIdle(2 * time.Second) {
		t.Fatal("some dial attempt goroutines did not return after cancellation")
	}

	calls := dialer.snapshot()
	canceled := 0
	for _, call := range calls {
		if call.Canceled {
			canceled++
		}
	}
	if canceled < 3 {
		t.Fatalf("only %d attempts observed cancellation, want >= 3", canceled)
	}

	select {
	case <-winnerConn.closed:
		t.Fatal("the winning connection must not be closed by the engine")
	default:
	}
}

// TestScenario_ECONNREFUSED_ImmediateAdvance verifies fast fail-over on an
// explicit refusal without waiting the full Connection Attempt Delay.
func TestScenario_ECONNREFUSED_ImmediateAdvance(t *testing.T) {
	cases := []struct {
		name    string
		wrapped bool
	}{
		{name: "raw syscall error", wrapped: false},
		{name: "wrapped net.OpError", wrapped: true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			resolver := newScriptedResolver()
			resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
			resolver.aIPs = []net.IP{parseIP("198.51.100.1")}

			dialer := newFakeDialer()
			v6Addr := "[2001:db8::1]:443"
			v4Addr := "198.51.100.1:443"
			v4Conn := newFakeConn()

			dialer.handlers[v6Addr] = func(context.Context, *dialCall) (net.Conn, error) {
				if tc.wrapped {
					return nil, &net.OpError{
						Op:   "dial",
						Net:  "tcp",
						Addr: &net.TCPAddr{IP: parseIP("2001:db8::1"), Port: 443},
						Err:  syscall.ECONNREFUSED,
					}
				}
				return nil, syscall.ECONNREFUSED
			}
			dialer.handlers[v4Addr] = func(context.Context, *dialCall) (net.Conn, error) {
				return v4Conn, nil
			}

			engine := he.New(
				he.WithResolver(resolver),
				he.WithDialer(dialer),
				he.WithResolutionDelay(10*time.Millisecond),
				he.WithConnectionAttemptDelay(5*time.Second),
				he.WithAttemptDelayBounds(time.Millisecond, 30*time.Second),
			)

			ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
			defer cancel()

			start := time.Now()
			conn, err := engine.DialContext(ctx, "tcp", "refused.example:443")
			elapsed := time.Since(start)
			if err != nil {
				t.Fatalf("DialContext: %v", err)
			}
			if winner, ok := conn.(*fakeConn); !ok || winner != v4Conn {
				t.Fatal("returned connection is not the IPv4 winner")
			}
			defer conn.Close()

			calls := dialer.snapshot()
			if len(calls) != 2 || calls[0].Addr != v6Addr || calls[1].Addr != v4Addr {
				t.Fatalf("unexpected call sequence: %+v", calls)
			}
			if advance := calls[1].Start.Sub(calls[0].End); advance > 200*time.Millisecond {
				t.Fatalf("advance after ECONNREFUSED took %v; expected immediate", advance)
			}
			if elapsed > 500*time.Millisecond {
				t.Fatalf("Dial took %v; engine waited for the 5s stagger despite refusal", elapsed)
			}
			select {
			case <-v4Conn.closed:
				t.Fatal("winner connection was closed by the engine")
			default:
			}
		})
	}
}

// TestAllCandidatesRefused aggregates every attempt error and still advances
// through the whole list immediately.
func TestAllCandidatesRefused_AggregatesErrors(t *testing.T) {
	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1"), parseIP("2001:db8::2")}
	resolver.aIPs = []net.IP{parseIP("198.51.100.1"), parseIP("198.51.100.2")}

	dialer := newFakeDialer()
	dialer.fallback = func(context.Context, *dialCall) (net.Conn, error) {
		return nil, syscall.ECONNREFUSED
	}

	engine := he.New(
		he.WithResolver(resolver),
		he.WithDialer(dialer),
		he.WithResolutionDelay(10*time.Millisecond),
		he.WithConnectionAttemptDelay(10*time.Second),
		he.WithAttemptDelayBounds(time.Millisecond, 60*time.Second),
	)

	ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()

	start := time.Now()
	_, err := engine.DialContext(ctx, "tcp", "all-refused.example:443")
	elapsed := time.Since(start)
	if err == nil {
		t.Fatal("expected Dial to fail when every candidate is refused")
	}
	if !errors.Is(err, syscall.ECONNREFUSED) {
		t.Fatalf("error chain does not contain ECONNREFUSED: %v", err)
	}
	var dialErr *he.DialError
	if !errors.As(err, &dialErr) {
		t.Fatalf("expected *he.DialError, got %T: %v", err, err)
	}
	if len(dialErr.Attempts) != 4 {
		t.Fatalf("DialError.Attempts = %d, want 4", len(dialErr.Attempts))
	}
	if calls := dialer.snapshot(); len(calls) != 4 {
		t.Fatalf("dial calls = %d, want all 4 candidates", len(calls))
	}
	if elapsed > time.Second {
		t.Fatalf("refusal chain through all candidates took %v", elapsed)
	}
}

// TestContextCancellationStopsAttempts verifies parent cancellation tears
// down all in-flight attempts.
func TestContextCancellationStopsAttempts(t *testing.T) {
	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
	resolver.aIPs = []net.IP{parseIP("198.51.100.1")}

	dialer := newFakeDialer() // default handler blocks until ctx done
	engine := he.New(
		he.WithResolver(resolver),
		he.WithDialer(dialer),
		he.WithResolutionDelay(10*time.Millisecond),
		he.WithConnectionAttemptDelay(10*time.Millisecond),
		he.WithAttemptDelayBounds(time.Millisecond, 5*time.Second),
	)

	ctx, cancel := context.WithCancel(context.Background())
	go func() {
		time.Sleep(60 * time.Millisecond)
		cancel()
	}()

	_, err := engine.DialContext(ctx, "tcp", "cancel.example:443")
	if !errors.Is(err, context.Canceled) {
		t.Fatalf("expected context.Canceled, got %v", err)
	}
	if !dialer.waitIdle(2 * time.Second) {
		t.Fatal("dial attempts did not return after context cancellation")
	}
}

// TestRealNetLoopbackEndToEnd wires the standard-library resolver adapter
// (via injected scripted families) and real net.Dialer against a live TCP
// listener; the IPv6 loopback candidate is refused on an IPv4-only listener
// and the engine fast-advances to IPv4.
func TestRealNetLoopbackEndToEnd(t *testing.T) {
	listener := listenLoopback(t)
	defer listener.Close()
	port := listener.Addr().(*net.TCPAddr).Port

	accepted := make(chan net.Conn, 1)
	go func() {
		serverConn, acceptErr := listener.Accept()
		if acceptErr == nil {
			accepted <- serverConn
		}
	}()

	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{net.ParseIP("::1")}
	resolver.aIPs = []net.IP{net.ParseIP("127.0.0.1")}

	engine := he.New(
		he.WithResolver(resolver),
		// NetDialer is the default; set it explicitly to document the wiring.
		he.WithDialer(he.NetDialer{}),
		he.WithResolutionDelay(20*time.Millisecond),
		he.WithConnectionAttemptDelay(100*time.Millisecond),
		he.WithAttemptDelayBounds(time.Millisecond, 5*time.Second),
	)

	ctx, cancel := context.WithTimeout(context.Background(), 5*time.Second)
	defer cancel()

	conn, err := engine.Dial(ctx, "tcp", "loopback.test", port)
	if err != nil {
		t.Fatalf("Dial to loopback listener: %v", err)
	}
	defer conn.Close()

	var server net.Conn
	select {
	case server = <-accepted:
	case <-time.After(2 * time.Second):
		t.Fatal("listener never accepted a connection")
	}
	defer server.Close()

	payload := []byte("real-tcp-roundtrip")
	if _, err := server.Write(payload); err != nil {
		t.Fatalf("server write: %v", err)
	}
	_ = conn.SetReadDeadline(time.Now().Add(2 * time.Second))
	buf := make([]byte, len(payload))
	if _, err := io.ReadFull(conn, buf); err != nil {
		t.Fatalf("client read: %v", err)
	}
	if string(buf) != string(payload) {
		t.Fatalf("round-trip payload = %q", buf)
	}
}

// TestRealNetClosedPortReturnsRefused verifies the production dialer path
// surfaces ECONNREFUSED through the engine error chain.
func TestRealNetClosedPortReturnsRefused(t *testing.T) {
	listener := listenLoopback(t)
	port := listener.Addr().(*net.TCPAddr).Port
	if err := listener.Close(); err != nil {
		t.Fatalf("close listener: %v", err)
	}

	resolver := newScriptedResolver()
	resolver.aIPs = []net.IP{net.ParseIP("127.0.0.1")}
	engine := he.New(
		he.WithResolver(resolver),
		he.WithResolutionDelay(10*time.Millisecond),
	)

	ctx, cancel := context.WithTimeout(context.Background(), 2*time.Second)
	defer cancel()
	_, err := engine.Dial(ctx, "tcp", "closed.test", port)
	if !errors.Is(err, syscall.ECONNREFUSED) {
		t.Fatalf("expected ECONNREFUSED in error chain, got %v", err)
	}
}

func TestDialContext_InvalidAddress(t *testing.T) {
	engine := he.New()
	_, err := engine.DialContext(context.Background(), "tcp", "no-port")
	if err == nil {
		t.Fatal("expected error for address without port")
	}
}
