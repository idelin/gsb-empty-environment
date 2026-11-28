package rediscluster

import (
	"errors"
	"sync"
	"time"
)

// Default client tuning.
const (
	DefaultMaxRedirects = 16
	DefaultMinBackoff   = 5 * time.Millisecond
	DefaultMaxBackoff   = 200 * time.Millisecond
)

// ClientConfig tunes a Client.
type ClientConfig struct {
	// MaxRedirects caps the total number of MOVED/ASK/TRYAGAIN retries.
	MaxRedirects int
	// MinBackoff is the first TRYAGAIN backoff.
	MinBackoff time.Duration
	// MaxBackoff caps the exponential TRYAGAIN backoff.
	MaxBackoff time.Duration
	// BeforeRetry, when set, is invoked before each TRYAGAIN sleep. Tests
	// use it to migrate the remaining keys and force deterministic progress.
	BeforeRetry func(attempt int, err error)
}

// ClientStats reports smart-client counters.
type ClientStats struct {
	MOVED    int
	ASK      int
	TRYAGAIN int
	Retries  int
}

// Client is a smart Redis Cluster client. It keeps a local 16384-entry slot
// table and applies the exact redirection rules:
//
//   - MOVED permanently refreshes the table;
//   - ASK never touches the table and only sends ASKING + original command
//     to the migration target once;
//   - TRYAGAIN triggers an exponential backoff retry.
type Client struct {
	cluster *Cluster
	cfg     ClientConfig

	mu       sync.RWMutex
	table    [HashSlots]string
	sessions map[string]*Session

	statsMu sync.Mutex
	stats   ClientStats
}

// NewClient builds a smart client and seeds its slot table from the current
// cluster ownership.
func NewClient(cluster *Cluster, cfg ClientConfig) (*Client, error) {
	if cluster == nil {
		return nil, ErrNoNode
	}
	if cfg.MaxRedirects <= 0 {
		cfg.MaxRedirects = DefaultMaxRedirects
	}
	if cfg.MinBackoff <= 0 {
		cfg.MinBackoff = DefaultMinBackoff
	}
	if cfg.MaxBackoff <= 0 {
		cfg.MaxBackoff = DefaultMaxBackoff
	}
	client := &Client{
		cluster:  cluster,
		cfg:      cfg,
		sessions: make(map[string]*Session),
	}
	client.RefreshTable()
	return client, nil
}

// RefreshTable rebuilds the local slot table from the cluster metadata.
func (c *Client) RefreshTable() {
	c.mu.Lock()
	defer c.mu.Unlock()
	for slot := 0; slot < HashSlots; slot++ {
		c.table[slot] = c.cluster.SlotOwner(slot)
	}
}

// Stats returns a copy of the redirection counters.
func (c *Client) Stats() ClientStats {
	c.statsMu.Lock()
	defer c.statsMu.Unlock()
	return c.stats
}

// SlotTarget returns the locally cached owner of slot.
func (c *Client) SlotTarget(slot int) string {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.table[slot]
}

func (c *Client) session(addr string) *Session {
	c.mu.Lock()
	defer c.mu.Unlock()
	session, ok := c.sessions[addr]
	if !ok {
		node := c.cluster.Node(addr)
		if node == nil {
			return nil
		}
		session = node.Session()
		c.sessions[addr] = session
	}
	return session
}

func (c *Client) record(err error) {
	c.statsMu.Lock()
	defer c.statsMu.Unlock()
	var moved *MovedError
	var ask *AskError
	switch {
	case errors.As(err, &moved):
		c.stats.MOVED++
	case errors.As(err, &ask):
		c.stats.ASK++
	case errors.Is(err, ErrTryAgain):
		c.stats.TRYAGAIN++
	}
}

func (c *Client) backoff(attempt int) time.Duration {
	backoff := c.cfg.MinBackoff << attempt
	if backoff <= 0 || backoff > c.cfg.MaxBackoff {
		backoff = c.cfg.MaxBackoff
	}
	return backoff
}

// run executes op against the slot table, applying MOVED/ASK/TRYAGAIN
// handling until success or the redirect budget is exhausted.
func (c *Client) run(slot int, op func(addr string, session *Session) error) error {
	attempt := 0

	for {
		c.mu.RLock()
		addr := c.table[slot]
		c.mu.RUnlock()
		if addr == "" {
			c.RefreshTable()
			addr = c.SlotTarget(slot)
			if addr == "" {
				return ErrNoNode
			}
		}

		session := c.session(addr)
		if session == nil {
			return ErrNoNode
		}

		err := op(addr, session)
		if err == nil {
			return nil
		}

		c.record(err)
		attempt++
		if attempt > c.cfg.MaxRedirects {
			return errors.Join(ErrMaxRedirects, err)
		}

		var moved *MovedError
		var ask *AskError
		switch {
		case errors.As(err, &moved):
			// Permanent topology change: update the slot table.
			c.mu.Lock()
			c.table[moved.TargetSlot] = moved.TargetNode
			c.mu.Unlock()

		case errors.As(err, &ask):
			// Temporary redirection: do NOT touch the slot table. Send
			// exactly one ASKING + original command to the target.
			target := c.session(ask.TargetNode)
			if target == nil {
				return ErrNoNode
			}
			if askErr := target.Asking(); askErr != nil {
				return askErr
			}
			if askErr := op(ask.TargetNode, target); askErr != nil {
				if errors.As(askErr, &moved) {
					c.mu.Lock()
					c.table[moved.TargetSlot] = moved.TargetNode
					c.mu.Unlock()
					continue
				}
				return askErr
			}
			return nil

		case errors.Is(err, ErrTryAgain):
			c.statsMu.Lock()
			c.stats.Retries++
			c.statsMu.Unlock()
			if c.cfg.BeforeRetry != nil {
				c.cfg.BeforeRetry(attempt, err)
			}
			time.Sleep(c.backoff(attempt - 1))

		default:
			return err
		}
	}
}

// Get executes a routed single-key GET.
func (c *Client) Get(key string) (string, error) {
	slot := Slot(key)
	var result string
	err := c.run(slot, func(_ string, session *Session) error {
		value, err := session.Get(key)
		if err != nil {
			return err
		}
		result = value
		return nil
	})
	return result, err
}

// Set executes a routed single-key SET.
func (c *Client) Set(key, value string) error {
	return c.run(Slot(key), func(_ string, session *Session) error {
		return session.Set(key, value)
	})
}

// MGet executes a routed multi-key GET. All keys must share a hash slot.
func (c *Client) MGet(keys ...string) ([]*string, error) {
	if len(keys) == 0 {
		return nil, ErrWrongArguments
	}
	slot := Slot(keys[0])
	for _, key := range keys[1:] {
		if Slot(key) != slot {
			return nil, ErrCrossSlot
		}
	}

	var values []*string
	err := c.run(slot, func(_ string, session *Session) error {
		out, err := session.MGet(keys...)
		if err != nil {
			return err
		}
		values = out
		return nil
	})
	return values, err
}

// MSet executes an atomic routed multi-key SET. All keys must share a hash
// slot.
func (c *Client) MSet(pairs map[string]string) error {
	if len(pairs) == 0 {
		return ErrWrongArguments
	}
	var slot int
	first := true
	for key := range pairs {
		if first {
			slot = Slot(key)
			first = false
			continue
		}
		if Slot(key) != slot {
			return ErrCrossSlot
		}
	}

	return c.run(slot, func(_ string, session *Session) error {
		return session.MSet(pairs)
	})
}

// Close releases every cached node session.
func (c *Client) Close() {
	c.mu.Lock()
	defer c.mu.Unlock()
	for _, session := range c.sessions {
		session.Close()
	}
	c.sessions = make(map[string]*Session)
}
