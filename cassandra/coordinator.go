package cassandra

import (
	"context"
	"errors"
	"sort"
	"sync"
	"time"
)

// HintWriter delivers a replayed hint back onto its target replica. The
// Transport satisfies this interface directly.
type HintWriter interface {
	WriteHint(ctx context.Context, target string, mutation Mutation) error
}

// WriteHint adapts the generic Transport write method to hint replay.
func (t *Transport) WriteHint(ctx context.Context, target string, mutation Mutation) error {
	return t.Write(ctx, target, mutation)
}

// SpeculativeRetryPolicy controls hedged reads. HedgeAfter of zero disables
// speculation. MaxHedges bounds extra requests per read.
type SpeculativeRetryPolicy struct {
	HedgeAfter time.Duration
	MaxHedges  int
}

// Config configures a Coordinator.
type Config struct {
	Topology     *Topology
	RF           map[string]int
	LocalDC      string
	Transport    *Transport
	Hints        *HintManager
	ReadTimeout  time.Duration
	WriteTimeout time.Duration
	Hedge        SpeculativeRetryPolicy
	Clock        Clock
}

// WriteResult summarizes a coordinator write.
type WriteResult struct {
	Acks        []string
	Unavailable []string
	Hinted      []string
	HintErrors  map[string]error
}

// ReadResult summarizes a coordinator read.
type ReadResult struct {
	Key            string
	Row            Row
	Acks           []string
	DigestMismatch bool
	Repaired       []string
	Hedged         bool
}

// Coordinator coordinates multi-DC reads, writes, read repair and hints.
type Coordinator struct {
	cfg   Config
	clock Clock

	replayMu sync.Mutex
}

// NewCoordinator validates the configuration and returns a ready coordinator.
func NewCoordinator(cfg Config) (*Coordinator, error) {
	if cfg.Topology == nil {
		return nil, errors.New("cassandra: coordinator requires a topology")
	}
	if cfg.Transport == nil {
		return nil, errors.New("cassandra: coordinator requires a transport")
	}
	if len(cfg.RF) == 0 {
		return nil, errors.New("cassandra: coordinator requires replication factors")
	}
	if cfg.Clock == nil {
		cfg.Clock = RealClock{}
	}
	if cfg.ReadTimeout <= 0 {
		cfg.ReadTimeout = 2 * time.Second
	}
	if cfg.WriteTimeout <= 0 {
		cfg.WriteTimeout = 2 * time.Second
	}
	return &Coordinator{cfg: cfg, clock: cfg.Clock}, nil
}

// Transport exposes the simulated transport.
func (c *Coordinator) Transport() *Transport { return c.cfg.Transport }

// Hints exposes the hint manager, which may be nil when hints are disabled.
func (c *Coordinator) Hints() *HintManager { return c.cfg.Hints }

// MarkNodeDown marks a replica unavailable and starts its hint window.
func (c *Coordinator) MarkNodeDown(address string) {
	c.cfg.Transport.SetNodeDown(address, true)
	if c.cfg.Hints != nil {
		c.cfg.Hints.MarkDown(address)
	}
}

// MarkNodeUp restores a replica and immediately replays any pending hints.
// Hints older than gc_grace_seconds are skipped during replay.
func (c *Coordinator) MarkNodeUp(ctx context.Context, address string) (ReplayResult, error) {
	c.cfg.Transport.SetNodeDown(address, false)
	if c.cfg.Hints == nil {
		return ReplayResult{Target: address}, nil
	}
	c.cfg.Hints.MarkUp(address)

	// Serialize replays for the same target so a retry cannot deliver a hint
	// twice concurrently. LWW makes duplicate delivery harmless anyway.
	c.replayMu.Lock()
	defer c.replayMu.Unlock()
	return c.cfg.Hints.Replay(ctx, address, c.cfg.Transport)
}

func (c *Coordinator) replicas(key string) ([]string, error) {
	return c.cfg.Topology.ReplicasFor(key, c.cfg.RF)
}

// Write fans a mutation out to every replica and blocks until the requested
// consistency level is satisfied. Down or failed replicas receive a hint
// whenever the hint window and byte quota allow it.
func (c *Coordinator) Write(ctx context.Context, cl ConsistencyLevel, mutation Mutation) (WriteResult, error) {
	req, err := BlockFor(cl, c.cfg.RF, c.cfg.LocalDC)
	if err != nil {
		return WriteResult{}, err
	}
	replicas, err := c.replicas(mutation.Key)
	if err != nil {
		return WriteResult{}, err
	}

	writeCtx, cancel := context.WithTimeout(ctx, c.cfg.WriteTimeout)
	defer cancel()

	var (
		mu          sync.Mutex
		wg          sync.WaitGroup
		acks        []string
		unavailable []string
		hinted      []string
		hintErrors  = make(map[string]error)
	)

	for _, address := range replicas {
		wg.Add(1)
		go func(address string) {
			defer wg.Done()
			writeErr := c.cfg.Transport.Write(writeCtx, address, mutation)
			mu.Lock()
			defer mu.Unlock()
			if writeErr == nil {
				acks = append(acks, address)
				return
			}
			unavailable = append(unavailable, address)
			if c.cfg.Hints != nil && errors.Is(writeErr, ErrNodeDown) {
				if hintErr := c.cfg.Hints.Store(address, mutation); hintErr != nil {
					hintErrors[address] = hintErr
				} else {
					hinted = append(hinted, address)
				}
			}
		}(address)
	}
	wg.Wait()

	result := WriteResult{
		Acks:        append([]string(nil), acks...),
		Unavailable: append([]string(nil), unavailable...),
		Hinted:      append([]string(nil), hinted...),
		HintErrors:  hintErrors,
	}
	if checkErr := req.Check(c.cfg.Topology, "write", acks); checkErr != nil {
		return result, checkErr
	}
	return result, nil
}

type readItem struct {
	address string
	digest  bool
	hedged  bool
}

// contactPlan builds the initial read requests: exactly one full data read
// (preferably in the local DC) plus digest reads for every other contacted
// replica. Per-DC consistency levels select their contacts independently per
// datacenter instead of taking a global prefix.
func (c *Coordinator) contactPlan(replicas []string, req AckRequirement) []readItem {
	chosen := c.chooseContacts(replicas, req)
	items := make([]readItem, 0, len(chosen))
	for i, address := range chosen {
		items = append(items, readItem{address: address, digest: i != 0})
	}
	// Move a local-DC contact into the full-data-read slot without changing
	// which slot (index zero) is the full read.
	if c.cfg.LocalDC != "" {
		for i := range items {
			node, ok := c.cfg.Topology.Lookup(items[i].address)
			if ok && node.DC == c.cfg.LocalDC {
				items[0], items[i] = items[i], items[0]
				items[0].digest = false
				if i != 0 {
					items[i].digest = true
				}
				break
			}
		}
	}
	return items
}

func (c *Coordinator) chooseContacts(replicas []string, req AckRequirement) []string {
	perDCRequired := req.PerDCRequired()
	if len(perDCRequired) == 0 {
		// Global levels (ONE, QUORUM, ALL) have no per-DC matrix: take the
		// block count from the front of the replica list.
		count := req.TotalRequired()
		if count > len(replicas) {
			count = len(replicas)
		}
		out := make([]string, count)
		copy(out, replicas)
		return out
	}

	chosen := make([]string, 0, len(replicas))
	used := map[string]bool{}
	dcs := c.cfg.Topology.Datacenters()
	for _, dc := range dcs {
		need := perDCRequired[dc]
		if need == 0 {
			continue
		}
		for _, address := range replicas {
			if need == 0 {
				break
			}
			node, ok := c.cfg.Topology.Lookup(address)
			if !ok || node.DC != dc || used[address] {
				continue
			}
			chosen = append(chosen, address)
			used[address] = true
			need--
		}
	}
	return chosen
}

type readResponse struct {
	item readItem
	resp ReadResponse
	err  error
}

func successfulAddresses(responses map[string]readResponse) []string {
	success := make([]string, 0, len(responses))
	for address, update := range responses {
		if update.err == nil {
			success = append(success, address)
		}
	}
	sort.Strings(success)
	return success
}
