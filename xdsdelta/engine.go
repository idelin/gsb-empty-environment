package xdsdelta

import (
	"errors"
	"fmt"
	"sort"
	"sync"
	"sync/atomic"
)

var (
	// ErrConnectionNotFound is returned when an operation references an unknown
	// connection ID.
	ErrConnectionNotFound = errors.New("xdsdelta: connection not found")
	// ErrInvalidRequest is returned for a malformed Delta request.
	ErrInvalidRequest = errors.New("xdsdelta: invalid delta request")
)

// Option configures an Engine.
type Option func(*Engine)

// WithClock injects a clock, primarily for deterministic NACK backoff tests.
func WithClock(clock Clock) Option {
	return func(engine *Engine) {
		if clock != nil {
			engine.clock = clock
		}
	}
}

// WithBackoffPolicy configures NACK retry backoff.
func WithBackoffPolicy(policy BackoffPolicy) Option {
	return func(engine *Engine) { engine.policy = policy.normalized() }
}

// Engine is the importable xDS Delta control-plane orchestrator. It owns the
// global configuration graph and all proxy connection transaction states.
type Engine struct {
	graph  *ConfigGraph
	clock  Clock
	policy BackoffPolicy

	mu          sync.RWMutex
	connections map[string]*Connection

	batchSeq atomic.Uint64
	connSeq  atomic.Uint64
}

// NewEngine creates an engine with a fresh graph and default production policy.
func NewEngine(options ...Option) *Engine {
	engine := &Engine{
		graph:       NewConfigGraph(),
		clock:       SystemClock{},
		policy:      DefaultBackoffPolicy(),
		connections: make(map[string]*Connection),
	}
	for _, option := range options {
		option(engine)
	}
	return engine
}

// Graph returns the global configuration graph.
func (e *Engine) Graph() *ConfigGraph { return e.graph }

// ConnectID registers a proxy connection with a caller-selected stable ID.
func (e *Engine) ConnectID(connectionID, nodeID string) (*Connection, error) {
	if connectionID == "" {
		return nil, fmt.Errorf("%w: connection ID is empty", ErrInvalidRequest)
	}

	e.mu.Lock()
	defer e.mu.Unlock()
	if _, exists := e.connections[connectionID]; exists {
		return nil, fmt.Errorf("xdsdelta: connection %q already exists", connectionID)
	}
	connection := newConnection(connectionID, nodeID)
	e.connections[connectionID] = connection
	return connection, nil
}

// Connect registers a connection using an engine-generated ID and node ID.
func (e *Engine) Connect(nodeID string) *Connection {
	connectionID := fmt.Sprintf("conn-%d", e.connSeq.Add(1))
	connection, err := e.ConnectID(connectionID, nodeID)
	if err != nil {
		panic(err)
	}
	return connection
}

// Connection returns a registered connection.
func (e *Engine) Connection(connectionID string) (*Connection, bool) {
	e.mu.RLock()
	defer e.mu.RUnlock()
	connection, ok := e.connections[connectionID]
	return connection, ok
}

// CloseConnection removes a connection and its per-proxy transaction state.
func (e *Engine) CloseConnection(connectionID string) bool {
	e.mu.Lock()
	defer e.mu.Unlock()
	if _, ok := e.connections[connectionID]; !ok {
		return false
	}
	delete(e.connections, connectionID)
	return true
}

// ApplyRequest updates subscriptions and processes an optional ACK/NACK nonce.
// Subscription operations are always applied, even when the carried nonce is
// stale and its transaction outcome is ignored.
func (e *Engine) ApplyRequest(connectionID string, request DeltaRequest) (*RequestResult, error) {
	connection, ok := e.Connection(connectionID)
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrConnectionNotFound, connectionID)
	}
	if !request.Type.Valid() {
		return nil, fmt.Errorf("%w: unsupported resource type %q", ErrInvalidRequest, request.Type)
	}

	snapshot := e.graph.Snapshot()
	now := e.clock.Now()

	connection.mu.Lock()
	defer connection.mu.Unlock()

	subscription := connection.ensureSubscription(request.Type)
	subscription.applyDeltaOperations(request)
	connection.markSubscribeForcedLocked(request)

	for name, version := range request.InitialVersions {
		ref := Ref{Type: request.Type, Name: name}
		state := connection.ensureState(ref)
		state.AckedVersion = version
		if resource, exists := snapshot.Get(ref); exists && resource.Version == version {
			state.AckedConfigFP = ConfigFingerprint(resource)
			state.AckedClosureFP = ClosureFingerprint(ref, snapshot)
		}
	}

	result := &RequestResult{
		ConnectionID: connection.ID,
		NodeID:       connection.NodeID,
		Type:         request.Type,
		Nonce:        request.Nonce,
		Subscription: subscription.view(),
	}

	if request.Nonce != "" {
		record := connection.findNonceLocked(request.Nonce)
		if record == nil ||
			record.Type != request.Type ||
			connection.currentNonce[request.Type] != record.Nonce ||
			record.Status != NoncePending {
			result.StaleNonce = true
			return result, nil
		}

		if request.Error != nil {
			connection.handleNACKLocked(record, request.Error, now)
			result.NACK = true
			result.Error = cloneErrorDetail(request.Error)
		} else {
			connection.handleACKLocked(record, now)
			result.ACK = true
		}
	}

	return result, nil
}

// Flush plans and enqueues the next atomic batch for one connection. It returns
// nil batch and nil error when no delta is currently due. A Reference Integrity
// failure returns *IntegrityError and withholds the whole batch.
func (e *Engine) Flush(connectionID string) (*Batch, error) {
	connection, ok := e.Connection(connectionID)
	if !ok {
		return nil, fmt.Errorf("%w: %q", ErrConnectionNotFound, connectionID)
	}

	snapshot := e.graph.Snapshot()
	now := e.clock.Now()
	batchID := e.batchSeq.Add(1)

	connection.mu.Lock()
	defer connection.mu.Unlock()
	return planConnectionLocked(connection, batchID, e.policy, now, snapshot)
}

// FlushResult is the per-connection outcome of FlushAll.
type FlushResult struct {
	ConnectionID string
	Batch        *Batch
	Err          error
}

// FlushAll performs a deterministic fanout sweep over all registered connections
// in sorted ID order. Each connection gets an independent plan and nonce queue.
func (e *Engine) FlushAll() []FlushResult {
	e.mu.RLock()
	connectionIDs := make([]string, 0, len(e.connections))
	for connectionID := range e.connections {
		connectionIDs = append(connectionIDs, connectionID)
	}
	e.mu.RUnlock()
	sort.Strings(connectionIDs)

	results := make([]FlushResult, 0, len(connectionIDs))
	for _, connectionID := range connectionIDs {
		batch, err := e.Flush(connectionID)
		results = append(results, FlushResult{
			ConnectionID: connectionID,
			Batch:        batch,
			Err:          err,
		})
	}
	return results
}

// SnapshotConnection returns a race-safe diagnostic copy of one connection.
func (e *Engine) SnapshotConnection(connectionID string) (ConnectionSnapshot, bool) {
	connection, ok := e.Connection(connectionID)
	if !ok {
		return ConnectionSnapshot{}, false
	}
	connection.mu.Lock()
	defer connection.mu.Unlock()
	return connection.snapshotLocked(), true
}

// ConnectionCount returns the number of registered proxy connections.
func (e *Engine) ConnectionCount() int {
	e.mu.RLock()
	defer e.mu.RUnlock()
	return len(e.connections)
}
