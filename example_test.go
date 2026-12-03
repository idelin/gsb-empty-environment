package happyeyeballs_test

import (
	"context"
	"fmt"
	"net"
	"time"

	he "prescreen.local/ps-62a2678b6a"
)

// ExampleNew shows the intended wiring: inject scripted/real resolver and
// dialer abstractions, tune the RFC 8305 delays, and dial a dual-stack host.
func ExampleNew() {
	resolver := newScriptedResolver()
	resolver.aaaaIPs = []net.IP{net.ParseIP("2001:db8::1")}
	resolver.aIPs = []net.IP{net.ParseIP("198.51.100.1")}

	dialer := newFakeDialer()
	dialer.fallback = func(context.Context, *dialCall) (net.Conn, error) {
		return newFakeConn(), nil
	}

	engine := he.New(
		he.WithResolver(resolver),
		he.WithDialer(dialer),
		he.WithResolutionDelay(10*time.Millisecond),
		he.WithConnectionAttemptDelay(250*time.Millisecond),
	)

	conn, err := engine.DialContext(context.Background(), "tcp", "example.com:443")
	if err != nil {
		panic(err)
	}
	defer conn.Close()

	calls := dialer.snapshot()
	fmt.Println("first dial:", calls[0].Addr)
	// Output: first dial: [2001:db8::1]:443
}
