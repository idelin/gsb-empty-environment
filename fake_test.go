package happyeyeballs_test

import (
	"context"
	"io"
	"net"
	"sync"
	"time"
)

// sleepCtx waits d or until ctx is canceled.
func sleepCtx(ctx context.Context, d time.Duration) error {
	if d <= 0 {
		return nil
	}
	timer := time.NewTimer(d)
	defer timer.Stop()
	select {
	case <-timer.C:
		return nil
	case <-ctx.Done():
		return ctx.Err()
	}
}

func parseIP(s string) net.IP {
	ip := net.ParseIP(s)
	if ip == nil {
		panic("bad test IP " + s)
	}
	return ip
}

// scriptedResolver is a DNSResolver whose A/AAAA answers are delayed and
// controlled independently.
type scriptedResolver struct {
	mu sync.Mutex

	aIPs    []net.IP
	aaaaIPs []net.IP
	aErr    error
	aaaaErr error

	aDelay    time.Duration
	aaaaDelay time.Duration

	aStartAt    time.Time
	aaaaStartAt time.Time

	aReturnedErr    error
	aaaaReturnedErr error

	aStarted    chan struct{}
	aaaaStarted chan struct{}
}

func newScriptedResolver() *scriptedResolver {
	return &scriptedResolver{
		aStarted:    make(chan struct{}, 8),
		aaaaStarted: make(chan struct{}, 8),
	}
}

func (r *scriptedResolver) LookupA(ctx context.Context, host string) ([]net.IP, error) {
	r.mu.Lock()
	r.aStartAt = time.Now()
	delay := r.aDelay
	r.mu.Unlock()
	select {
	case r.aStarted <- struct{}{}:
	default:
	}
	if err := sleepCtx(ctx, delay); err != nil {
		r.mu.Lock()
		r.aReturnedErr = err
		r.mu.Unlock()
		return nil, err
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.aReturnedErr = r.aErr
	return r.aIPs, r.aErr
}

func (r *scriptedResolver) LookupAAAA(ctx context.Context, host string) ([]net.IP, error) {
	r.mu.Lock()
	r.aaaaStartAt = time.Now()
	delay := r.aaaaDelay
	r.mu.Unlock()
	select {
	case r.aaaaStarted <- struct{}{}:
	default:
	}
	if err := sleepCtx(ctx, delay); err != nil {
		r.mu.Lock()
		r.aaaaReturnedErr = err
		r.mu.Unlock()
		return nil, err
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	r.aaaaReturnedErr = r.aaaaErr
	return r.aaaaIPs, r.aaaaErr
}

func (r *scriptedResolver) startGap() time.Duration {
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.aStartAt.IsZero() || r.aaaaStartAt.IsZero() {
		return -1
	}
	return r.aStartAt.Sub(r.aaaaStartAt).Abs()
}

func (r *scriptedResolver) aaaaErrEventually(timeout time.Duration) error {
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		r.mu.Lock()
		err := r.aaaaReturnedErr
		r.mu.Unlock()
		if err != nil {
			return err
		}
		time.Sleep(2 * time.Millisecond)
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	return r.aaaaReturnedErr
}

// dialCall records one DialContext invocation.
type dialCall struct {
	Addr     string
	Start    time.Time
	End      time.Time
	Err      error
	Canceled bool
}

type dialHandler func(ctx context.Context, call *dialCall) (net.Conn, error)

// fakeDialer is a recording Dialer with per-address scripted handlers.
type fakeDialer struct {
	mu       sync.Mutex
	calls    []*dialCall
	startSig chan string
	started  int
	finished int

	handlers map[string]dialHandler
	fallback dialHandler
}

func newFakeDialer() *fakeDialer {
	return &fakeDialer{
		startSig: make(chan string, 256),
		handlers: make(map[string]dialHandler),
	}
}

func (d *fakeDialer) DialContext(ctx context.Context, network, address string) (net.Conn, error) {
	call := &dialCall{Addr: address, Start: time.Now()}
	d.mu.Lock()
	d.started++
	d.calls = append(d.calls, call)
	handler := d.handlers[address]
	if handler == nil {
		handler = d.fallback
	}
	d.mu.Unlock()

	select {
	case d.startSig <- address:
	default:
	}

	var conn net.Conn
	var err error
	if handler != nil {
		conn, err = handler(ctx, call)
	} else {
		<-ctx.Done()
		conn, err = nil, ctx.Err()
	}

	d.mu.Lock()
	call.End = time.Now()
	call.Err = err
	call.Canceled = ctx.Err() != nil
	d.finished++
	d.mu.Unlock()
	return conn, err
}

// snapshot returns copies of all calls in invocation order.
func (d *fakeDialer) snapshot() []dialCall {
	d.mu.Lock()
	defer d.mu.Unlock()
	out := make([]dialCall, len(d.calls))
	for i, call := range d.calls {
		out[i] = *call
	}
	return out
}

// waitForStarts waits until at least n start signals have been observed.
func waitForStarts(d *fakeDialer, n int, timeout time.Duration) bool {
	deadline := time.Now().Add(timeout)
	seen := 0
	for seen < n {
		remaining := time.Until(deadline)
		if remaining <= 0 {
			return false
		}
		select {
		case <-d.startSig:
			seen++
		case <-time.After(remaining):
			return false
		}
	}
	return true
}

// waitIdle polls until every entered call has returned and the count stays
// stable briefly, accounting for goroutines that have not entered yet.
func (d *fakeDialer) waitIdle(timeout time.Duration) bool {
	deadline := time.Now().Add(timeout)
	lastStarted, lastFinished := -1, -1
	stableSince := time.Time{}
	for time.Now().Before(deadline) {
		d.mu.Lock()
		started, finished := d.started, d.finished
		d.mu.Unlock()
		if started > 0 && started == finished {
			if started == lastStarted && finished == lastFinished {
				if time.Since(stableSince) > 15*time.Millisecond {
					return true
				}
			} else {
				stableSince = time.Now()
			}
		}
		lastStarted, lastFinished = started, finished
		time.Sleep(2 * time.Millisecond)
	}
	return false
}

// fakeConn is a net.Conn that tracks Close calls without real I/O.
type fakeConn struct {
	closeOnce sync.Once
	closed    chan struct{}
}

func newFakeConn() *fakeConn {
	return &fakeConn{closed: make(chan struct{})}
}

func (c *fakeConn) Close() error {
	c.closeOnce.Do(func() { close(c.closed) })
	return nil
}

func (c *fakeConn) Read([]byte) (int, error)         { return 0, io.EOF }
func (c *fakeConn) Write(p []byte) (int, error)      { return len(p), nil }
func (c *fakeConn) LocalAddr() net.Addr              { return fakeAddr("fake-local") }
func (c *fakeConn) RemoteAddr() net.Addr             { return fakeAddr("fake-remote") }
func (c *fakeConn) SetDeadline(time.Time) error      { return nil }
func (c *fakeConn) SetReadDeadline(time.Time) error  { return nil }
func (c *fakeConn) SetWriteDeadline(time.Time) error { return nil }

type fakeAddr string

func (a fakeAddr) Network() string { return "fake" }
func (a fakeAddr) String() string  { return string(a) }
