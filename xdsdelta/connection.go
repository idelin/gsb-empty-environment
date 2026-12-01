package xdsdelta

import (
	"sort"
	"sync"
	"time"
)

// NonceStatus is the lifecycle state of one typed Delta response nonce.
type NonceStatus string

const (
	NoncePending NonceStatus = "pending"
	NonceACKed   NonceStatus = "acked"
	NonceNACKed  NonceStatus = "nacked"
)

// NonceRecord is one entry in a connection's independent nonce queue.
type NonceRecord struct {
	Nonce            string
	Type             ResourceType
	BatchID          uint64
	Status           NonceStatus
	SentAt           time.Time
	ResolvedAt       time.Time
	Resources        map[string]string
	RemovedResources []string
	Error            *ErrorDetail
}

// ResourceState tracks the last confirmed and last attempted version for one
// resource on one connection.
type ResourceState struct {
	Ref Ref

	AckedVersion      string
	AckedConfigFP     string
	AckedClosureFP    string
	SentVersion       string
	SentConfigFP      string
	SentClosureFP     string
	FailedVersion     string
	FailedConfigFP    string
	FailedClosureFP   string
	FailureCount      int
	LastError         *ErrorDetail
	LastSentAt        time.Time
	LastACKAt         time.Time
	LastNACKAt        time.Time
	RetryDelay        time.Duration
	RetryNotBefore    time.Time
	RetryKey          string
	RemovalPending    bool
	RemovalFailed     bool
	RemovalRetryKey   string
	RemovalRetryUntil time.Time
}

// Connection is one data-plane proxy xDS session. Its mutex protects all
// subscription, version, and nonce state.
type Connection struct {
	ID     string
	NodeID string

	mu sync.Mutex

	subs          map[ResourceType]*Subscription
	states        map[Ref]*ResourceState
	nonces        []*NonceRecord
	currentNonce  map[ResourceType]string
	forceNames    map[ResourceType]map[string]struct{}
	forceWildcard map[ResourceType]bool
	nextNonce     uint64
	lastBlocked   *IntegrityReport
}

func newConnection(id, nodeID string) *Connection {
	return &Connection{
		ID:            id,
		NodeID:        nodeID,
		subs:          make(map[ResourceType]*Subscription),
		states:        make(map[Ref]*ResourceState),
		nonces:        make([]*NonceRecord, 0),
		currentNonce:  make(map[ResourceType]string),
		forceNames:    make(map[ResourceType]map[string]struct{}),
		forceWildcard: make(map[ResourceType]bool),
	}
}

func (c *Connection) ensureSubscription(t ResourceType) *Subscription {
	subscription, ok := c.subs[t]
	if !ok {
		subscription = newSubscription(t)
		c.subs[t] = subscription
	}
	return subscription
}

func (c *Connection) ensureState(ref Ref) *ResourceState {
	state, ok := c.states[ref]
	if !ok {
		state = &ResourceState{Ref: ref}
		c.states[ref] = state
	}
	return state
}

func (c *Connection) findNonceLocked(nonce string) *NonceRecord {
	for _, record := range c.nonces {
		if record.Nonce == nonce {
			return record
		}
	}
	return nil
}

func (c *Connection) markSubscribeForcedLocked(request DeltaRequest) {
	for _, name := range request.Subscribe {
		if name == WildcardName {
			c.forceWildcard[request.Type] = true
			continue
		}
		names, ok := c.forceNames[request.Type]
		if !ok {
			names = make(map[string]struct{})
			c.forceNames[request.Type] = names
		}
		names[name] = struct{}{}
	}
}

func (c *Connection) handleACKLocked(record *NonceRecord, now time.Time) {
	record.Status = NonceACKed
	record.ResolvedAt = now

	for name, version := range record.Resources {
		ref := Ref{Type: record.Type, Name: name}
		state := c.states[ref]
		if state == nil {
			continue
		}
		state.AckedVersion = version
		state.AckedConfigFP = state.SentConfigFP
		state.AckedClosureFP = state.SentClosureFP
		state.FailedVersion = ""
		state.FailedConfigFP = ""
		state.FailedClosureFP = ""
		state.FailureCount = 0
		state.LastError = nil
		state.RetryDelay = 0
		state.RetryNotBefore = time.Time{}
		state.RetryKey = ""
		state.RemovalPending = false
		state.RemovalFailed = false
		state.RemovalRetryKey = ""
		state.RemovalRetryUntil = time.Time{}
		state.LastACKAt = now
	}

	for _, name := range record.RemovedResources {
		delete(c.states, Ref{Type: record.Type, Name: name})
	}
	delete(c.currentNonce, record.Type)
}

func (c *Connection) handleNACKLocked(record *NonceRecord, detail *ErrorDetail, now time.Time) {
	record.Status = NonceNACKed
	record.ResolvedAt = now
	record.Error = cloneErrorDetail(detail)

	for name, version := range record.Resources {
		ref := Ref{Type: record.Type, Name: name}
		state := c.ensureState(ref)
		state.FailedVersion = version
		state.FailedConfigFP = state.SentConfigFP
		state.FailedClosureFP = state.SentClosureFP
		state.FailureCount++
		state.LastError = cloneErrorDetail(detail)
		state.LastNACKAt = now
		state.RemovalPending = false
	}

	for _, name := range record.RemovedResources {
		ref := Ref{Type: record.Type, Name: name}
		state := c.ensureState(ref)
		state.RemovalFailed = true
		state.RemovalPending = false
		state.FailureCount++
		state.LastError = cloneErrorDetail(detail)
		state.LastNACKAt = now
		state.RemovalRetryKey = ""
		state.RemovalRetryUntil = time.Time{}
	}
	delete(c.currentNonce, record.Type)
}

func (c *Connection) snapshotLocked() ConnectionSnapshot {
	snapshot := ConnectionSnapshot{
		ID:            c.ID,
		NodeID:        c.NodeID,
		CurrentNonces: make(map[ResourceType]string, len(c.currentNonce)),
	}
	for typ, nonce := range c.currentNonce {
		snapshot.CurrentNonces[typ] = nonce
	}

	for _, typ := range allResourceTypes {
		if subscription, ok := c.subs[typ]; ok {
			snapshot.Subscriptions = append(snapshot.Subscriptions, subscription.view())
		}
	}
	for typ := range c.subs {
		if !supportedTypeOrder(typ) {
			snapshot.Subscriptions = append(snapshot.Subscriptions, c.subs[typ].view())
		}
	}

	for _, state := range c.states {
		view := ResourceStateView{
			Ref:            state.Ref,
			AckedVersion:   state.AckedVersion,
			SentVersion:    state.SentVersion,
			FailedVersion:  state.FailedVersion,
			FailureCount:   state.FailureCount,
			LastError:      cloneErrorDetail(state.LastError),
			LastSentAt:     state.LastSentAt,
			LastACKAt:      state.LastACKAt,
			LastNACKAt:     state.LastNACKAt,
			RetryDelay:     state.RetryDelay,
			RetryNotBefore: state.RetryNotBefore,
			RemovalPending: state.RemovalPending,
			RemovalFailed:  state.RemovalFailed,
		}
		snapshot.Resources = append(snapshot.Resources, view)
	}
	sort.Slice(snapshot.Resources, func(i, j int) bool {
		return snapshot.Resources[i].Ref.String() < snapshot.Resources[j].Ref.String()
	})

	for _, record := range c.nonces {
		view := NonceRecordView{
			Nonce:            record.Nonce,
			Type:             record.Type,
			BatchID:          record.BatchID,
			Status:           record.Status,
			SentAt:           record.SentAt,
			ResolvedAt:       record.ResolvedAt,
			Resources:        cloneStringMap(record.Resources),
			RemovedResources: append([]string(nil), record.RemovedResources...),
			Error:            cloneErrorDetail(record.Error),
		}
		snapshot.Nonces = append(snapshot.Nonces, view)
	}

	if c.lastBlocked != nil {
		report := *c.lastBlocked
		report.Requested = append([]Ref(nil), c.lastBlocked.Requested...)
		report.Closure = append([]Ref(nil), c.lastBlocked.Closure...)
		report.Missing = append([]MissingDependency(nil), c.lastBlocked.Missing...)
		snapshot.LastBlocked = &report
	}
	return snapshot
}

func supportedTypeOrder(t ResourceType) bool {
	for _, candidate := range allResourceTypes {
		if candidate == t {
			return true
		}
	}
	return false
}

func cloneStringMap(input map[string]string) map[string]string {
	if input == nil {
		return nil
	}
	result := make(map[string]string, len(input))
	for key, value := range input {
		result[key] = value
	}
	return result
}
