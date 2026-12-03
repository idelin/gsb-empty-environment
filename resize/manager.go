package resize

import (
	"context"
	"errors"
	"fmt"
	"sort"
	"sync"
	"time"
)

// DefaultMemorySafetyMargin is the default fractional headroom required between
// current memory usage and a reduced memory limit: usage must be <= limit*(1-margin).
const DefaultMemorySafetyMargin = 0.10

// maxEventLog keeps the in-memory event ring bounded.
const maxEventLog = 2048

// EventType classifies coordinator events.
type EventType string

const (
	EventPodRegistered    EventType = "PodRegistered"
	EventPodRemoved       EventType = "PodRemoved"
	EventCapacityReleased EventType = "CapacityReleased"
	EventResizeProposed   EventType = "ResizeProposed"
	EventResizeInProgress EventType = "ResizeInProgress"
	EventResizeDeferred   EventType = "ResizeDeferred"
	EventDeferredWake     EventType = "DeferredWake"
	EventResizeCompleted  EventType = "ResizeCompleted"
	EventResizeInfeasible EventType = "ResizeInfeasible"
	EventResizeRolledBack EventType = "ResizeRolledBack"
)

// Event is an observable coordinator occurrence.
type Event struct {
	At         time.Time   `json:"at"`
	Type       EventType   `json:"type"`
	PodKey     string      `json:"podKey,omitempty"`
	PodName    string      `json:"podName,omitempty"`
	AttemptID  string      `json:"attemptID,omitempty"`
	Phase      ResizePhase `json:"phase,omitempty"`
	Reason     Reason      `json:"reason,omitempty"`
	Message    string      `json:"message,omitempty"`
	QueueDepth int         `json:"queueDepth"`
}

// Config configures a Manager. All fields except Node capacity have defaults.
type Config struct {
	// NodeName is the node this coordinator owns.
	NodeName string
	// Capacity is the node's total capacity (CPU millis / memory bytes).
	Capacity Resources
	// Reserved is system/kubelet reserved capacity subtracted from Capacity.
	Reserved Resources
	// Runtime performs cgroup updates, container restarts and usage reads.
	// When nil an in-memory FakeRuntime is installed.
	Runtime Runtime
	// Clock injects time for deterministic tests; defaults to time.Now.
	Clock func() time.Time
	// MemorySafetyMargin is the fractional safety headroom for memory shrinks.
	// Defaults to DefaultMemorySafetyMargin (0.10).
	MemorySafetyMargin float64
	// EventBuffer is the subscription channel buffer size (default 256).
	EventBuffer int
}

// PodRegistration registers a running pod with its current committed spec and
// optional Status.AllocatedResources per container name. When Allocated is
// nil, each container's allocated request defaults to spec resources.requests.
type PodRegistration struct {
	Key       string
	Spec      PodSpec
	Allocated map[string]Resources
}

type podState struct {
	key       string
	spec      PodSpec
	qos       QoSClass
	allocated map[string]Resources
	active    *attempt
	last      ResizeStatus
}

type attempt struct {
	id     string
	req    ResizeRequest
	fsm    *ResizeFSM
	status ResizeStatus
	plan   *resizePlan
	item   *DeferredItem
}

// Manager is the node resource management control-plane state machine. It is
// safe for concurrent use: all submissions are serialized by an internal
// mutex, which mirrors the Kubelet node resize manager's single admission
// lane and guarantees the Spec / AllocatedResources / runtime views never
// diverge partially.
type Manager struct {
	mu      sync.Mutex
	cfg     Config
	node    *NodeState
	runtime Runtime
	queue   *PriorityQueue
	pods    map[string]*podState
	events  []Event
	eventCh chan Event
}

// NewManager creates a Coordinator for one node.
func NewManager(cfg Config) *Manager {
	if cfg.Clock == nil {
		cfg.Clock = time.Now
	}
	if cfg.MemorySafetyMargin == 0 {
		cfg.MemorySafetyMargin = DefaultMemorySafetyMargin
	}
	if cfg.Runtime == nil {
		cfg.Runtime = NewFakeRuntime()
	}
	buf := cfg.EventBuffer
	if buf <= 0 {
		buf = 256
	}
	m := &Manager{
		cfg:     cfg,
		node:    NewNodeState(cfg.NodeName, cfg.Capacity),
		runtime: cfg.Runtime,
		queue:   NewPriorityQueue(),
		pods:    make(map[string]*podState),
		eventCh: make(chan Event, buf),
	}
	m.node.Reserved = cfg.Reserved
	return m
}

// Coordinator is an alias for Manager for callers that prefer the
// "coordinator" naming from the task description.
type Coordinator = Manager

// NewCoordinator is an alias constructor for NewManager.
func NewCoordinator(cfg Config) *Manager { return NewManager(cfg) }

// ResizeManager is another alias for Manager.
type ResizeManager = Manager

// NewResizeManager is an alias constructor for NewManager.
func NewResizeManager(cfg Config) *Manager { return NewManager(cfg) }

// Runtime exposes the configured runtime adapter (often *FakeRuntime in tests).
func (m *Manager) Runtime() Runtime { return m.runtime }

func (m *Manager) now() time.Time { return m.cfg.Clock() }

// Subscribe returns the event channel. Events are also retained in the
// in-memory log accessible via Events. Sends are non-blocking so a slow
// subscriber never stalls the state machine.
func (m *Manager) Subscribe() <-chan Event { return m.eventCh }

// Events returns a copy of the recent event log (oldest first).
func (m *Manager) Events() []Event {
	m.mu.Lock()
	defer m.mu.Unlock()
	out := make([]Event, len(m.events))
	copy(out, m.events)
	return out
}

func (m *Manager) emitLocked(ev Event) {
	if ev.At.IsZero() {
		ev.At = m.now()
	}
	ev.QueueDepth = m.queue.Len()
	m.events = append(m.events, ev)
	if len(m.events) > maxEventLog {
		m.events = m.events[len(m.events)-maxEventLog:]
	}
	select {
	case m.eventCh <- ev:
	default:
	}
}

// RegisterPod registers a currently running pod and adds its committed
// allocation to the node accounting.
func (m *Manager) RegisterPod(reg PodRegistration) (PodSnapshot, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	if reg.Key == "" {
		return PodSnapshot{}, fmt.Errorf("%w: pod key is required", ErrInvalidRequest)
	}
	if len(reg.Spec.Containers) == 0 {
		return PodSnapshot{}, fmt.Errorf("%w: pod %s has no containers", ErrInvalidRequest, reg.Key)
	}
	if _, exists := m.pods[reg.Key]; exists {
		return PodSnapshot{}, fmt.Errorf("%w: key=%s", ErrPodExists, reg.Key)
	}
	if m.node.Name != "" && reg.Spec.NodeName != "" && reg.Spec.NodeName != m.node.Name {
		return PodSnapshot{}, fmt.Errorf("%w: pod nodeName %q does not match coordinator node %q",
			ErrInvalidRequest, reg.Spec.NodeName, m.node.Name)
	}

	allocated := make(map[string]Resources, len(reg.Spec.Containers))
	var allocatedTotal Resources
	for _, c := range reg.Spec.Containers {
		if c.Name == "" {
			return PodSnapshot{}, fmt.Errorf("%w: container with empty name", ErrInvalidRequest)
		}
		if err := c.Resources.Valid(); err != nil {
			return PodSnapshot{}, &ValidationError{
				Kind: ReasonInvalidSpec,
				Violations: []FieldViolation{{
					Field: fmt.Sprintf("containers[%s].resources", c.Name), New: err.Error(),
				}},
				Cause: ErrInvalidRequest,
			}
		}
		if a, ok := reg.Allocated[c.Name]; ok {
			if !a.Valid() {
				return PodSnapshot{}, fmt.Errorf("%w: allocated resources for %s invalid", ErrInvalidRequest, c.Name)
			}
			allocated[c.Name] = a
		} else {
			allocated[c.Name] = c.Resources.Requests
		}
		allocatedTotal = allocatedTotal.Add(allocated[c.Name])
	}

	p := &podState{
		key:       reg.Key,
		spec:      clonePodSpec(reg.Spec),
		qos:       QoSOf(requirementSlice(reg.Spec)),
		allocated: allocated,
	}
	m.pods[reg.Key] = p
	m.node.AddAllocated(allocatedTotal)
	m.emitLocked(Event{
		Type: EventPodRegistered, PodKey: reg.Key, PodName: reg.Spec.Name,
		Message: fmt.Sprintf("registered qos=%s allocated=%s", p.qos, allocatedTotal),
	})
	return m.snapshotPodLocked(p), nil
}

// RemovePod removes a pod, releases its committed allocation, drops any
// deferred queue items for it and immediately re-evaluates the priority queue
// (auto-waking waiters that now fit).
func (m *Manager) RemovePod(podKey string) (*ReevalReport, error) {
	m.mu.Lock()
	defer m.mu.Unlock()

	p, ok := m.pods[podKey]
	if !ok {
		return nil, fmt.Errorf("%w: key=%s", ErrPodNotFound, podKey)
	}
	freed := Resources{}
	for _, a := range p.allocated {
		freed = freed.Add(a)
	}
	m.node.SubAllocated(freed)

	removed := m.queue.RemoveForPod(podKey)
	for _, item := range removed {
		if p.active == nil || p.active.item == item {
			item.canceled = true
		}
	}
	delete(m.pods, podKey)
	m.emitLocked(Event{
		Type: EventPodRemoved, PodKey: podKey, PodName: p.spec.Name,
		Message: fmt.Sprintf("removed and released %s; dropped %d queued request(s)", freed, len(removed)),
	})
	m.emitLocked(Event{Type: EventCapacityReleased, PodKey: podKey, Reason: "pod-removed", Message: freed.String()})
	return m.reevaluateLocked(context.Background(), "pod-removed:"+podKey)
}

// SubmitResize accepts a concurrent resize request and coordinates it through
// the state machine. Concurrent calls are serialized at the node admission
// lane. A capacity-oversell result is returned as Phase==PhaseDeferred with a
// nil error; hard validation/runtime failures return a non-nil typed error and
// a result carrying the terminal phase.
func (m *Manager) SubmitResize(ctx context.Context, req ResizeRequest) (*ResizeResult, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.submitLocked(ctx, req)
}

func (m *Manager) submitLocked(ctx context.Context, req ResizeRequest) (*ResizeResult, error) {
	req = cloneRequest(req)
	p, ok := m.pods[req.PodKey]
	if !ok {
		return nil, fmt.Errorf("%w: key=%s", ErrPodNotFound, req.PodKey)
	}
	if p.active != nil && !p.active.fsm.Phase().Terminal() {
		return &ResizeResult{PodKey: req.PodKey, Phase: p.active.fsm.Phase(), Status: cloneStatus(p.active.status)},
			fmt.Errorf("%w: pod=%s active phase=%s", ErrPodResizeActive, req.PodKey, p.active.fsm.Phase())
	}

	plan, verr := buildPlan(m.node, p, req)
	a := m.newAttemptLocked(req)
	if verr != nil {
		kind := classifyReason(verr)
		_ = a.fsm.Transition(PhaseInfeasible, kind)
		a.status.Phase = PhaseInfeasible
		a.status.Reason = kind
		a.status.Message = verr.Error()
		a.status.UpdatedAt = m.now()
		p.last = a.status
		m.emitLocked(Event{
			Type: EventResizeInfeasible, PodKey: p.key, PodName: p.spec.Name,
			AttemptID: a.id, Phase: PhaseInfeasible, Reason: kind, Message: verr.Error(),
		})
		return &ResizeResult{PodKey: p.key, Phase: PhaseInfeasible, Status: cloneStatus(a.status)}, verr
	}
	a.plan = plan
	a.status.Changes = changeStatuses(plan)
	m.emitLocked(Event{
		Type: EventResizeProposed, PodKey: p.key, PodName: p.spec.Name,
		AttemptID: a.id, Phase: PhaseProposed,
		Message: fmt.Sprintf("plan: %d container(s), projected=%s", len(plan.changes), plan.projectedAllocated),
	})

	if !m.node.CanAdmit(plan.projectedAllocated) {
		capErr := &CapacityError{
			Node: m.node.Name, Needed: PositiveDelta(plan.newPodRequests, plan.oldPodRequests),
			Free: m.node.Free(), ProjectedAllocated: plan.projectedAllocated, Capacity: m.node.Allocatable(),
		}
		if err := a.fsm.Transition(PhaseDeferred, ReasonCapacity); err != nil {
			return nil, err
		}
		a.status.Phase = PhaseDeferred
		a.status.Reason = ReasonCapacity
		a.status.Message = capErr.Error()
		a.status.Queued = true
		a.status.UpdatedAt = m.now()

		item := &DeferredItem{
			Request:    req,
			Status:     &a.status,
			Priority:   req.Priority,
			Seq:        nextQueueSeq(),
			EnqueuedAt: m.now(),
			WaitCount:  1,
		}
		a.item = item
		p.active = a
		m.queue.PushItem(item)
		m.emitLocked(Event{
			Type: EventResizeDeferred, PodKey: p.key, PodName: p.spec.Name,
			AttemptID: a.id, Phase: PhaseDeferred, Reason: ReasonCapacity,
			Message: capErr.Error(),
		})
		return &ResizeResult{PodKey: p.key, Phase: PhaseDeferred, Status: cloneStatus(a.status)}, nil
	}

	p.active = a
	res, err := m.executeAttemptLocked(ctx, p, a, plan)
	if err != nil {
		return res, err
	}
	// A committed resize may free node capacity (scale-down); auto-wake the
	// priority queue in the same admission lane before returning.
	if res != nil && res.Phase == PhaseCompleted {
		report, _ := m.reevaluateLocked(ctx, "resize-commit:"+p.key)
		res.Woken = report.Woken
	}
	return res, nil
}

func (m *Manager) newAttemptLocked(req ResizeRequest) *attempt {
	now := m.now()
	submitted := req.SubmittedAt
	if submitted.IsZero() {
		submitted = now
	}
	a := &attempt{
		id:  nextAttemptID(),
		req: req,
		fsm: NewResizeFSM(m.cfg.Clock),
		status: ResizeStatus{
			AttemptID:   "",
			Phase:       "",
			Priority:    req.Priority,
			SubmittedAt: submitted,
			UpdatedAt:   now,
		},
	}
	a.status.AttemptID = a.id
	_ = a.fsm.Transition(PhaseProposed, ReasonNone)
	a.status.Phase = a.fsm.Phase()
	return a
}

// executeAttemptLocked runs the transactional execution:
//  1. memory-shrink safety preflight for every shrinking container,
//  2. hot cgroup updates for NotRequired containers (spec order),
//  3. one coordinated restart batch for all RestartContainer containers,
//  4. atomic commit of Spec + AllocatedResources + node accounting.
//
// Any failure triggers reverse-order compensation of every applied action;
// the committed view is never mutated before full success.
func (m *Manager) executeAttemptLocked(ctx context.Context, p *podState, a *attempt, plan *resizePlan) (*ResizeResult, error) {
	if err := a.fsm.Transition(PhaseInProgress, ReasonNone); err != nil {
		return nil, err
	}
	a.status.Phase = PhaseInProgress
	a.status.Queued = false
	a.status.StartedAt = m.now()
	a.status.Attempts++
	a.status.UpdatedAt = m.now()
	m.emitLocked(Event{
		Type: EventResizeInProgress, PodKey: p.key, PodName: p.spec.Name,
		AttemptID: a.id, Phase: PhaseInProgress,
		Message: fmt.Sprintf("executing %d change(s); hot=%v restart=%v", len(plan.changes), plan.hasHot, plan.hasRestart),
	})

	// compensators are appended in application order and run in reverse.
	var compensators []func(context.Context) error
	changeIndex := make(map[string]int, len(plan.changes))
	for i := range plan.changes {
		changeIndex[plan.changes[i].name] = i
	}
	markApplied := func(name string, applied, restarted bool, msg string) {
		idx := changeIndex[name]
		a.status.Changes[idx].Applied = applied
		a.status.Changes[idx].Restarted = restarted
		a.status.Changes[idx].Message = msg
	}

	fail := func(cause error) (*ResizeResult, error) {
		return m.rollbackLocked(ctx, p, a, plan, cause, compensators)
	}

	// Step 1: memory safety preflight for all memory limit decreases before
	// any forward mutation, so an unsafe shrink aborts with nothing applied.
	margin := m.cfg.MemorySafetyMargin
	for _, ch := range plan.changes {
		if !ch.memoryShrink {
			continue
		}
		usage, err := m.runtime.MemoryUsage(ctx, ch.runtimeKey)
		if err != nil {
			return fail(&ApplyError{Container: ch.name, Operation: "MemoryUsage", Err: err})
		}
		newLimit := ch.new.Limits.MemoryBytes
		if !memorySafe(usage, newLimit, margin) {
			return fail(&MemorySafetyError{
				Container:    ch.name,
				CurrentUsage: usage,
				NewLimit:     newLimit,
				Margin:       margin,
				SafeUsage:    safeMemoryUsage(newLimit, margin),
			})
		}
	}

	// Step 2: hot in-place cgroup updates for NotRequired containers.
	for _, ch := range plan.changes {
		if ch.policy != PolicyNotRequired {
			continue
		}
		if err := m.runtime.ApplyResources(ctx, ch.runtimeKey, ch.new); err != nil {
			return fail(&ApplyError{Container: ch.name, Operation: "ApplyResources", Err: err})
		}
		markApplied(ch.name, true, false, "cgroup resources updated in place")
		old := ch.old
		key := ch.runtimeKey
		compensators = append(compensators, func(c context.Context) error {
			return m.runtime.ApplyResources(c, key, old)
		})
	}

	// Step 3: coordinated restart group for RestartContainer containers.
	var restartChanges []plannedChange
	for _, ch := range plan.changes {
		if ch.policy == PolicyRestartContainer {
			restartChanges = append(restartChanges, ch)
		}
	}
	if len(restartChanges) > 0 {
		ops := make([]RestartOp, 0, len(restartChanges))
		oldOps := make([]RestartOp, 0, len(restartChanges))
		for _, ch := range restartChanges {
			ops = append(ops, RestartOp{ContainerID: ch.runtimeKey, Container: ch.name, Desired: ch.new})
			oldOps = append(oldOps, RestartOp{ContainerID: ch.runtimeKey, Container: ch.name, Desired: ch.old})
		}
		if batch, ok := m.runtime.(BatchRestarter); ok {
			if err := batch.RestartContainers(ctx, ops); err != nil {
				return fail(&ApplyError{Container: joinNames(restartChanges), Operation: "RestartContainers", Err: err})
			}
			for _, ch := range restartChanges {
				markApplied(ch.name, true, true, "coordinated restart batch applied new resources")
			}
			batchRT := batch
			compensators = append(compensators, func(c context.Context) error {
				return batchRT.RestartContainers(c, oldOps)
			})
		} else {
			for _, ch := range restartChanges {
				if err := m.runtime.RestartContainer(ctx, ch.runtimeKey, ch.new); err != nil {
					return fail(&ApplyError{Container: ch.name, Operation: "RestartContainer", Err: err})
				}
				markApplied(ch.name, true, true, "container restarted with new resources")
				old := ch.old
				key := ch.runtimeKey
				compensators = append(compensators, func(c context.Context) error {
					return m.runtime.RestartContainer(c, key, old)
				})
			}
		}
	}

	// Step 4: atomic commit of the desired spec and admitted allocation.
	for _, ch := range plan.changes {
		idx := containerIndex(p.spec, ch.name)
		if idx >= 0 {
			p.spec.Containers[idx].Resources = ch.new
			p.spec.Containers[idx].Policy = ch.policy
		}
		p.allocated[ch.name] = ch.new.Requests
	}
	m.node.CommitResize(plan.oldPodRequests, plan.newPodRequests)

	now := m.now()
	if err := a.fsm.Transition(PhaseCompleted, ReasonCompleted); err != nil {
		return nil, err
	}
	a.status.Phase = PhaseCompleted
	a.status.Reason = ReasonCompleted
	a.status.Message = "all container changes applied and allocation committed"
	a.status.Queued = false
	a.status.CompletedAt = now
	a.status.UpdatedAt = now
	p.active = nil
	p.last = cloneStatus(a.status)
	m.emitLocked(Event{
		Type: EventResizeCompleted, PodKey: p.key, PodName: p.spec.Name,
		AttemptID: a.id, Phase: PhaseCompleted, Reason: ReasonCompleted,
		Message: a.status.Message,
	})
	return &ResizeResult{PodKey: p.key, Phase: PhaseCompleted, Status: cloneStatus(a.status)}, nil
}

// rollbackLocked compensates applied actions in reverse order and restores the
// terminal RolledBack view. The committed spec/allocation/node accounting were
// never mutated, so the coordinator view is already at the previous atomic
// state; compensation restores the runtime cgroup view to match it.
func (m *Manager) rollbackLocked(ctx context.Context, p *podState, a *attempt, plan *resizePlan, cause error, compensators []func(context.Context) error) (*ResizeResult, error) {
	var compErrs []CompensationError
	for i := len(compensators) - 1; i >= 0; i-- {
		if err := compensators[i](ctx); err != nil {
			compErrs = append(compErrs, CompensationError{Operation: "compensate", Err: err})
		}
	}
	reason := ReasonRuntimeFailure
	var memErr *MemorySafetyError
	if errors.As(cause, &memErr) {
		reason = ReasonMemorySafety
	}
	now := m.now()
	if a.fsm.Phase() == PhaseInProgress {
		_ = a.fsm.Transition(PhaseRolledBack, ReasonRollback)
	}
	a.status.Phase = PhaseRolledBack
	a.status.Reason = reason
	a.status.Message = cause.Error()
	a.status.Queued = false
	a.status.CompletedAt = now
	a.status.UpdatedAt = now
	p.active = nil
	p.last = cloneStatus(a.status)
	m.emitLocked(Event{
		Type: EventResizeRolledBack, PodKey: p.key, PodName: p.spec.Name,
		AttemptID: a.id, Phase: PhaseRolledBack, Reason: reason,
		Message: cause.Error(),
	})
	rb := &RollbackError{Cause: cause, CompensationErrors: compErrs}
	return &ResizeResult{PodKey: p.key, Phase: PhaseRolledBack, Status: cloneStatus(a.status)}, rb
}

// ReevaluateDeferred runs one priority-ordered wake-up pass over the deferred
// queue using the current node allocation. It is also invoked automatically
// after resource release (RemovePod / scale-down commit).
func (m *Manager) ReevaluateDeferred(ctx context.Context) (*ReevalReport, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.reevaluateLocked(ctx, "manual-reevaluate")
}

// NotifyResourcesReleased records a capacity-release event and immediately
// re-evaluates the Deferred queue, auto-waking priority waiters that now fit.
func (m *Manager) NotifyResourcesReleased(ctx context.Context, reason string) (*ReevalReport, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	if reason == "" {
		reason = "external-release"
	}
	m.emitLocked(Event{Type: EventCapacityReleased, Reason: Reason(reason), Message: reason})
	return m.reevaluateLocked(ctx, reason)
}

func (m *Manager) reevaluateLocked(ctx context.Context, reason string) (*ReevalReport, error) {
	report := &ReevalReport{Reason: reason}
	for m.queue.Len() > 0 {
		item := m.queue.Peek()
		if item == nil {
			break
		}
		p, ok := m.pods[item.Request.PodKey]
		if !ok || item.canceled {
			m.queue.PopItem()
			report.Dropped = append(report.Dropped, item.Request.PodKey)
			continue
		}
		a := p.active
		if a == nil || a.item != item || a.fsm.Phase() != PhaseDeferred {
			m.queue.PopItem()
			report.Dropped = append(report.Dropped, item.Request.PodKey)
			continue
		}
		m.queue.PopItem() // take the head; re-push if it still cannot be admitted

		plan, verr := buildPlan(m.node, p, item.Request)
		if verr != nil {
			kind := classifyReason(verr)
			_ = a.fsm.Transition(PhaseInfeasible, kind)
			a.status.Phase = PhaseInfeasible
			a.status.Reason = kind
			a.status.Message = verr.Error()
			a.status.UpdatedAt = m.now()
			p.active = nil
			p.last = cloneStatus(a.status)
			m.emitLocked(Event{
				Type: EventResizeInfeasible, PodKey: p.key, PodName: p.spec.Name,
				AttemptID: a.id, Phase: PhaseInfeasible, Reason: kind, Message: verr.Error(),
			})
			report.Dropped = append(report.Dropped, p.key)
			continue
		}

		if !m.node.CanAdmit(plan.projectedAllocated) {
			// Strict priority barrier: the highest-priority waiter gets the
			// first claim on newly freed capacity; if it still does not fit,
			// this pass stops and waits for the next release event.
			item.WaitCount++
			a.status.Reason = ReasonCapacity
			a.status.Message = (&CapacityError{
				Node: m.node.Name, Needed: PositiveDelta(plan.newPodRequests, plan.oldPodRequests),
				Free: m.node.Free(), ProjectedAllocated: plan.projectedAllocated, Capacity: m.node.Allocatable(),
			}).Error()
			a.status.UpdatedAt = m.now()
			item.Status = &a.status
			m.queue.PushItem(item)
			break
		}

		res, err := m.executeAttemptLocked(ctx, p, a, plan)
		if err != nil {
			// Terminal rollback/infeasible; the item is already off the queue
			// and the committed view is intact. Continue the pass.
			continue
		}
		if res != nil && res.Phase == PhaseCompleted {
			report.Woken = append(report.Woken, p.key)
			m.emitLocked(Event{
				Type: EventDeferredWake, PodKey: p.key, PodName: p.spec.Name,
				AttemptID: a.id, Phase: PhaseCompleted, Reason: ReasonCompleted,
				Message: "deferred request admitted after capacity release",
			})
		}
	}
	report.StillQueued = m.queue.Len()
	return report, nil
}

// Node returns a consistent node capacity snapshot.
func (m *Manager) Node() NodeSnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()
	return m.node.Snapshot(m.queue.Len())
}

// UpdateNodeCapacity replaces the node total capacity (for example when a Node
// informer update arrives). It does not by itself re-evaluate the Deferred
// queue; call NotifyResourcesReleased or ReevaluateDeferred afterwards to give
// waiters the chance to claim the new headroom.
func (m *Manager) UpdateNodeCapacity(capacity Resources) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.node.Capacity = capacity
}

// Pod returns a consistent deep-copied pod snapshot.
func (m *Manager) Pod(podKey string) (PodSnapshot, bool) {
	m.mu.Lock()
	defer m.mu.Unlock()
	p, ok := m.pods[podKey]
	if !ok {
		return PodSnapshot{}, false
	}
	return m.snapshotPodLocked(p), true
}

// Pods returns all registered pod snapshots sorted by key.
func (m *Manager) Pods() []PodSnapshot {
	m.mu.Lock()
	defer m.mu.Unlock()
	keys := make([]string, 0, len(m.pods))
	for k := range m.pods {
		keys = append(keys, k)
	}
	sort.Strings(keys)
	out := make([]PodSnapshot, 0, len(keys))
	for _, k := range keys {
		out = append(out, m.snapshotPodLocked(m.pods[k]))
	}
	return out
}

// Queue returns the deferred queue in priority order.
func (m *Manager) Queue() []QueueItemView {
	m.mu.Lock()
	defer m.mu.Unlock()
	items := m.queue.Items()
	out := make([]QueueItemView, 0, len(items))
	for i, item := range items {
		podName := ""
		if p, ok := m.pods[item.Request.PodKey]; ok {
			podName = p.spec.Name
		}
		out = append(out, QueueItemView{
			Position:    i + 1,
			PodKey:      item.Request.PodKey,
			PodName:     podName,
			Priority:    item.Priority,
			Reason:      item.Status.Reason,
			Waiters:     item.WaitCount,
			SubmittedAt: item.EnqueuedAt,
		})
	}
	return out
}

func (m *Manager) snapshotPodLocked(p *podState) PodSnapshot {
	snap := PodSnapshot{
		Key:       p.key,
		PodUID:    p.spec.PodUID,
		Namespace: p.spec.Namespace,
		Name:      p.spec.Name,
		NodeName:  p.spec.NodeName,
		QoS:       p.qos,
		Spec:      clonePodSpec(p.spec),
		Allocated: make(map[string]Resources, len(p.allocated)),
	}
	for k, v := range p.allocated {
		snap.Allocated[k] = v
	}
	if p.active != nil {
		st := cloneStatus(p.active.status)
		snap.Resize = &st
	} else if p.last.AttemptID != "" {
		st := cloneStatus(p.last)
		snap.Resize = &st
	}
	return snap
}

func containerIndex(spec PodSpec, name string) int {
	for i, c := range spec.Containers {
		if c.Name == name {
			return i
		}
	}
	return -1
}

func changeStatuses(plan *resizePlan) []ContainerChangeStatus {
	out := make([]ContainerChangeStatus, 0, len(plan.changes))
	for _, ch := range plan.changes {
		out = append(out, ContainerChangeStatus{
			Name:   ch.name,
			Policy: ch.policy,
			From:   ch.old,
			To:     ch.new,
		})
	}
	return out
}

func joinNames(changes []plannedChange) string {
	names := make([]string, 0, len(changes))
	for _, ch := range changes {
		names = append(names, ch.name)
	}
	return fmt.Sprintf("%v", names)
}

func cloneStatus(s ResizeStatus) ResizeStatus {
	cp := s
	if s.Changes != nil {
		cp.Changes = make([]ContainerChangeStatus, len(s.Changes))
		copy(cp.Changes, s.Changes)
		for i := range cp.Changes {
			cp.Changes[i].From = s.Changes[i].From
			cp.Changes[i].To = s.Changes[i].To
		}
	}
	return cp
}

func clonePodSpec(s PodSpec) PodSpec {
	cp := s
	if s.Containers != nil {
		cp.Containers = make([]ContainerSpec, len(s.Containers))
		copy(cp.Containers, s.Containers)
	}
	return cp
}

func cloneRequest(r ResizeRequest) ResizeRequest {
	cp := r
	cp.Proposed = clonePodSpec(r.Proposed)
	return cp
}
