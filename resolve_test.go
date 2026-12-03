package happyeyeballs_test

import (
	"context"
	"net"
	"syscall"
	"testing"
	"time"

	he "prescreen.local/ps-62a2678b6a"
)

// TestResolution_ConcurrentFamiliesAlwaysMerged is a regression test for the
// resolution state machine: when A and AAAA answers are both available
// immediately (the common concurrent-query case), the engine must merge both
// families into the ordered candidate list instead of returning the family
// whose outcome the coordinator happened to observe first.
func TestResolution_ConcurrentFamiliesAlwaysMerged(t *testing.T) {
	for iteration := 0; iteration < 30; iteration++ {
		resolver := newScriptedResolver()
		resolver.aaaaIPs = []net.IP{parseIP("2001:db8::1")}
		resolver.aIPs = []net.IP{parseIP("198.51.100.1")}

		dialer := newFakeDialer()
		v6Addr := "[2001:db8::1]:443"
		v4Addr := "198.51.100.1:443"
		v4Conn := newFakeConn()
		dialer.handlers[v6Addr] = func(context.Context, *dialCall) (net.Conn, error) {
			return nil, syscall.ECONNREFUSED
		}
		dialer.handlers[v4Addr] = func(context.Context, *dialCall) (net.Conn, error) {
			return v4Conn, nil
		}

		engine := he.New(
			he.WithResolver(resolver),
			he.WithDialer(dialer),
			he.WithResolutionDelay(50*time.Millisecond),
			he.WithConnectionAttemptDelay(5*time.Second),
			he.WithAttemptDelayBounds(time.Millisecond, 30*time.Second),
		)

		ctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
		conn, err := engine.DialContext(ctx, "tcp", "concurrent.example:443")
		cancel()
		if err != nil {
			t.Fatalf("iteration %d: Dial: %v", iteration, err)
		}
		_ = conn.Close()

		calls := dialer.snapshot()
		if len(calls) != 2 || calls[0].Addr != v6Addr || calls[1].Addr != v4Addr {
			t.Fatalf("iteration %d: expected merged [v6-refused, v4-ok], got %+v", iteration, calls)
		}
	}
}
