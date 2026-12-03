package dnstcp

import (
	"context"
	"errors"
	"net"
	"sync"
	"time"
)

// CollisionPolicy decides what happens when a second request reuses the
// exact (QueryID, QNAME, QTYPE) triple while the first is still in flight.
type CollisionPolicy int

const (
	// CollisionReject fails the colliding request immediately with
	// ErrCollision. This is the safe default for gateway frontends.
	CollisionReject CollisionPolicy = iota
	// CollisionQueue blocks the colliding caller until the previous slot
	// is released (by reply, timeout or shutdown), then lets it retry.
	CollisionQueue
)

var (
	// ErrClosed is returned after the multiplexer has shut down.
	ErrClosed = errors.New("dnstcp: connection closed")
	// ErrCollision means an identical (ID, QNAME, QTYPE) request is
	// already in flight and the policy is CollisionReject.
	ErrCollision = errors.New("dnstcp: colliding in-flight request")
	// ErrTimeout means the per-request deadline expired before a reply
	// matched the slot.
	ErrTimeout = errors.New("dnstcp: request timed out")
)

// Config tunes a Client. Zero values are replaced by conservative defaults
// in New/Dial.
type Config struct {
	// QueryTimeout bounds every Exchange call.
	QueryTimeout time.Duration
	// CollisionPolicy selects reject vs. queue behavior for reused keys.
	CollisionPolicy CollisionPolicy
	// Keepalive is the value advertised in the auto-appended option 11.
	Keepalive time.Duration
	// AutoKeepalive appends an OPT RR with option 11 to queries that
	// carry no OPT RR yet.
	AutoKeepalive bool
	// IdleTimeout is the initial idle close timer, renegotiated whenever
	// a response carries option 11 with a timeout value.
	IdleTimeout time.Duration
	// DrainTimeout bounds graceful shutdown while in-flight requests drain.
	DrainTimeout time.Duration
}

func (cfg Config) withDefaults() Config {
	if cfg.QueryTimeout <= 0 {
		cfg.QueryTimeout = 5 * time.Second
	}
	if cfg.IdleTimeout <= 0 {
		cfg.IdleTimeout = 30 * time.Second
	}
	if cfg.DrainTimeout <= 0 {
		cfg.DrainTimeout = 5 * time.Second
	}
	return cfg
}

// Stats is a point-in-time snapshot of multiplexer counters.
type Stats struct {
	InFlight           int
	TotalSent          uint64
	TotalReplies       uint64
	Timeouts           uint64
	Collisions         uint64
	UnsolicitedReplies uint64
	KeepaliveUpdates   uint64
	NegotiatedIdle     time.Duration
}

type slot struct {
	key   slotKey
	reply chan []byte
	done  chan struct{}
}

func newSlot(key slotKey) *slot {
	return &slot{
		key:   key,
		reply: make(chan []byte, 1),
		done:  make(chan struct{}),
	}
}

type halfCloseWriter interface {
	CloseWrite() error
}

// Client multiplexes many concurrent DNS queries over one RFC 7766 TCP
// connection. It tolerates reordered responses, arbitrary TCP byte
// boundaries, ID reuse collisions and RFC 7828 keepalive negotiation.
type Client struct {
	conn net.Conn
	fr   *FrameReader
	fw   *FrameWriter
	cfg  Config

	mu           sync.Mutex
	cond         *sync.Cond
	slots        map[slotKey]*slot
	waiters      map[slotKey][]chan struct{}
	shuttingDown bool
	closed       bool
	closeErr     error
	readDone     chan struct{}

	idle       *time.Timer
	idleActive bool
	idleValue  time.Duration

	stats Stats
}

// New wraps an existing connection (plain TCP, TLS, custom net.Conn).
// The read pump and idle timer start immediately.
func New(conn net.Conn, cfg Config) *Client {
	cfg = cfg.withDefaults()
	c := &Client{
		conn:      conn,
		fr:        NewFrameReader(conn),
		fw:        NewFrameWriter(conn),
		cfg:       cfg,
		slots:     make(map[slotKey]*slot),
		waiters:   make(map[slotKey][]chan struct{}),
		readDone:  make(chan struct{}),
		idleValue: cfg.IdleTimeout,
	}
	c.cond = sync.NewCond(&c.mu)
	go c.readLoop()
	c.mu.Lock()
	c.armIdleLocked()
	c.mu.Unlock()
	return c
}

// Dial opens a TCP connection and returns a multiplexing Client.
func Dial(ctx context.Context, network, address string, cfg Config) (*Client, error) {
	var dialer net.Dialer
	conn, err := dialer.DialContext(ctx, network, address)
	if err != nil {
		return nil, err
	}
	return New(conn, cfg), nil
}

// Exchange sends one DNS query and returns the response matched to its
// (QueryID, QNAME, QTYPE) slot. Reordered or duplicated network behavior
// cannot deliver another caller's answer here.
func (c *Client) Exchange(ctx context.Context, msg []byte) ([]byte, error) {
	if ctx == nil {
		ctx = context.Background()
	}
	key, err := QuestionKey(msg)
	if err != nil {
		return nil, err
	}
	if len(msg) > MaxMessageSize {
		return nil, ErrMessageTooLarge
	}

	out := msg
	if c.cfg.AutoKeepalive && !HasOPT(msg) {
		out = AppendOPT(msg, KeepaliveOPT(4096, c.cfg.Keepalive))
	}

	s, err := c.acquireSlot(ctx, key)
	if err != nil {
		return nil, err
	}

	queryCtx, cancel := context.WithTimeout(ctx, c.cfg.QueryTimeout)
	defer cancel()

	if err := c.fw.WriteFrame(out); err != nil {
		c.removeSlot(s)
		return nil, err
	}
	c.mu.Lock()
	c.stats.TotalSent++
	c.mu.Unlock()

	select {
	case reply := <-s.reply:
		return reply, nil
	case <-queryCtx.Done():
		c.removeSlot(s)
		c.mu.Lock()
		c.stats.Timeouts++
		c.mu.Unlock()
		if parentErr := ctx.Err(); parentErr != nil {
			return nil, parentErr
		}
		return nil, ErrTimeout
	case <-s.done:
		return nil, c.snapshotCloseErr()
	}
}

// acquireSlot reserves a key, applying the configured collision policy.
func (c *Client) acquireSlot(ctx context.Context, key slotKey) (*slot, error) {
	c.mu.Lock()
	for {
		if c.closed || c.shuttingDown {
			err := c.closeErrLocked()
			c.mu.Unlock()
			return nil, err
		}
		if _, exists := c.slots[key]; !exists {
			s := newSlot(key)
			c.slots[key] = s
			c.stopIdleLocked()
			c.mu.Unlock()
			return s, nil
		}
		c.stats.Collisions++
		if c.cfg.CollisionPolicy == CollisionReject {
			c.mu.Unlock()
			return nil, ErrCollision
		}
		ch := make(chan struct{})
		c.waiters[key] = append(c.waiters[key], ch)
		c.mu.Unlock()
		select {
		case <-ch:
		case <-ctx.Done():
			c.mu.Lock()
			c.detachWaiter(key, ch)
			c.mu.Unlock()
			return nil, ctx.Err()
		}
		c.mu.Lock()
	}
}

func (c *Client) detachWaiter(key slotKey, ch chan struct{}) {
	ws := c.waiters[key]
	for i, w := range ws {
		if w == ch {
			c.waiters[key] = append(ws[:i], ws[i+1:]...)
			if len(c.waiters[key]) == 0 {
				delete(c.waiters, key)
			}
			return
		}
	}
}

// removeSlot releases a key, waking any queued waiter and rearming the
// idle timer when the last in-flight request leaves.
func (c *Client) removeSlot(s *slot) {
	c.mu.Lock()
	if cur := c.slots[s.key]; cur == s {
		delete(c.slots, s.key)
		c.cond.Broadcast()
		c.wakeWaitersLocked(s.key)
		if len(c.slots) == 0 {
			c.armIdleLocked()
		}
	}
	c.mu.Unlock()
}

func (c *Client) wakeWaitersLocked(key slotKey) {
	ws := c.waiters[key]
	delete(c.waiters, key)
	for _, ch := range ws {
		close(ch)
	}
}

func (c *Client) readLoop() {
	defer close(c.readDone)
	for {
		msg, err := c.fr.ReadFrame()
		if err != nil {
			c.teardown(err)
			return
		}
		c.handleMessage(msg)
	}
}

func (c *Client) handleMessage(msg []byte) {
	key, err := QuestionKey(msg)
	if err != nil {
		// An unparseable response cannot be matched: RFC 7766 section 5
		// tells clients to ignore stray messages rather than drop the link.
		c.mu.Lock()
		c.stats.UnsolicitedReplies++
		c.mu.Unlock()
		return
	}

	if ka, kaErr := FindKeepalive(msg); kaErr == nil && ka.Present {
		c.applyKeepalive(ka)
	}

	c.mu.Lock()
	s, ok := c.slots[key]
	if !ok {
		c.stats.UnsolicitedReplies++
		c.mu.Unlock()
		return
	}
	delete(c.slots, key)
	c.stats.TotalReplies++
	c.cond.Broadcast()
	c.wakeWaitersLocked(key)
	if len(c.slots) == 0 {
		c.armIdleLocked()
	}
	c.mu.Unlock()

	s.reply <- msg
}

// applyKeepalive performs the RFC 7828 section 3.3 negotiation: a
// server-provided timeout wins; a bare option (no value) leaves the
// client's current timer untouched.
func (c *Client) applyKeepalive(ka KeepaliveOption) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.stats.KeepaliveUpdates++
	if ka.HasTimeout {
		c.idleValue = ka.Duration()
	}
	c.stats.NegotiatedIdle = c.idleValue
	if len(c.slots) == 0 && !c.shuttingDown && !c.closed {
		c.armIdleLocked()
	}
}

func (c *Client) armIdleLocked() {
	if c.shuttingDown || c.closed || len(c.slots) > 0 || c.idleValue <= 0 {
		c.stopIdleLocked()
		return
	}
	if c.idle == nil {
		c.idle = time.AfterFunc(c.idleValue, c.onIdle)
	} else {
		c.idle.Reset(c.idleValue)
	}
	c.idleActive = true
}

func (c *Client) stopIdleLocked() {
	if c.idle != nil {
		c.idle.Stop()
	}
	c.idleActive = false
}

func (c *Client) onIdle() {
	c.mu.Lock()
	if c.closed || c.shuttingDown || len(c.slots) > 0 || !c.idleActive {
		c.mu.Unlock()
		return
	}
	c.mu.Unlock()
	_ = c.Shutdown(context.Background())
}

// Shutdown performs a graceful FIN half-close and waits for in-flight
// requests to drain, bounded by Config.DrainTimeout. It then closes the
// full connection and fails any remaining requests.
func (c *Client) Shutdown(ctx context.Context) error {
	if ctx == nil {
		ctx = context.Background()
	}
	c.mu.Lock()
	if c.closed {
		err := c.closeErrLocked()
		c.mu.Unlock()
		return err
	}
	if !c.shuttingDown {
		c.shuttingDown = true
		c.stopIdleLocked()
		hw, canHalfClose := c.conn.(halfCloseWriter)
		c.mu.Unlock()
		if canHalfClose {
			if err := hw.CloseWrite(); err != nil {
				c.teardown(err)
				return err
			}
		}
	} else {
		c.mu.Unlock()
	}

	drainCtx, cancel := context.WithTimeout(ctx, c.cfg.DrainTimeout)
	defer cancel()

	drained := make(chan struct{})
	go func() {
		c.mu.Lock()
		for len(c.slots) > 0 && !c.closed {
			c.cond.Wait()
		}
		c.mu.Unlock()
		close(drained)
	}()

	select {
	case <-drained:
		c.teardown(ErrClosed)
		return nil
	case <-drainCtx.Done():
		if parentErr := ctx.Err(); parentErr != nil {
			c.teardown(parentErr)
			return parentErr
		}
		c.teardown(ErrTimeout)
		return ErrTimeout
	}
}

// Close immediately tears down the connection and fails every in-flight
// request with ErrClosed.
func (c *Client) Close() error {
	err := c.conn.Close()
	<-c.readDone
	return err
}

// teardown is the single terminal-state transition. It closes the socket,
// releases every slot and waiter, and stops the idle timer exactly once.
func (c *Client) teardown(err error) {
	c.mu.Lock()
	if c.closed {
		c.mu.Unlock()
		return
	}
	c.closed = true
	c.shuttingDown = true
	if err == nil {
		err = ErrClosed
	}
	c.closeErr = err
	c.stopIdleLocked()
	slots := c.slots
	waiters := c.waiters
	c.slots = make(map[slotKey]*slot)
	c.waiters = make(map[slotKey][]chan struct{})
	c.cond.Broadcast()
	c.mu.Unlock()

	_ = c.conn.Close()

	for _, s := range slots {
		close(s.done)
	}
	for _, ws := range waiters {
		for _, ch := range ws {
			close(ch)
		}
	}
}

// Stats returns an atomic snapshot of multiplexer counters.
func (c *Client) Stats() Stats {
	c.mu.Lock()
	defer c.mu.Unlock()
	s := c.stats
	s.InFlight = len(c.slots)
	return s
}

// LocalAddr reports the local network address.
func (c *Client) LocalAddr() net.Addr { return c.conn.LocalAddr() }

// RemoteAddr reports the peer network address.
func (c *Client) RemoteAddr() net.Addr { return c.conn.RemoteAddr() }

func (c *Client) snapshotCloseErr() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.closeErrLocked()
}

func (c *Client) closeErrLocked() error {
	if c.closeErr != nil {
		return c.closeErr
	}
	return ErrClosed
}
