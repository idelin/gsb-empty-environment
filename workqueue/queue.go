// Package workqueue provides a dependency-free, concurrency-safe reconcile
// work queue for cloud-native operators.
//
// The same comparable key is never executed by two workers at the same time.
// Add calls while a key is queued are coalesced. Add calls while the key is
// executing set a dirty marker; Done re-enqueues the key exactly once if the
// marker is set. Delayed and rate-limited enqueues use an injectable Clock so
// deterministic virtual-clock tests are possible.
package workqueue

import (
	"container/list"
	"context"
	"errors"
	"sync"
	"time"
)

// Priority levels. Larger values have higher scheduling priority.
const (
	PriorityLow    = 0
	PriorityNormal = 1
	PriorityHigh   = 2
)

// Option configures a Queue.
type Option func(*queueConfig)

type queueConfig struct {
	clock           Clock
	priorityLevels  int
	priorityWeights []int
	defaultPriority int
	backoffBase     time.Duration
	backoffFactor   float64
	backoffMax      time.Duration
	globalQPS       float64
	globalBurst     int
}

func defaultQueueConfig() queueConfig {
	return queueConfig{
		clock:           SystemClock{},
		priorityLevels:  3,
		priorityWeights: []int{1, 2, 4},
		defaultPriority: PriorityNormal,
		backoffBase:     10 * time.Millisecond,
		backoffFactor:   2,
		backoffMax:      30 * time.Second,
		globalQPS:       100,
		globalBurst:     100,
	}
}

// WithClock injects the time source used by delayed timers and the global
// token bucket.
func WithClock(clock Clock) Option {
	return func(cfg *queueConfig) {
		if clock != nil {
			cfg.clock = clock
		}
	}
}

// WithPriorityLevels configures the number of priority queues and the
// weighted scheduling weight for each level. Missing or non-positive weights
// become 1.
func WithPriorityLevels(levels int, weights ...int) Option {
	return func(cfg *queueConfig) {
		if levels > 0 {
			cfg.priorityLevels = levels
		}
		cfg.priorityWeights = append([]int(nil), weights...)
	}
}

// WithDefaultPriority sets the priority used by Add and delayed callbacks.
func WithDefaultPriority(priority int) Option {
	return func(cfg *queueConfig) { cfg.defaultPriority = priority }
}

// WithBackoff configures per-key exponential backoff.
func WithBackoff(base, max time.Duration, factor float64) Option {
	return func(cfg *queueConfig) {
		cfg.backoffBase = base
		cfg.backoffMax = max
		cfg.backoffFactor = factor
	}
}

// WithGlobalRateLimit configures the global token bucket. A non-positive qps
// disables the global limiter.
func WithGlobalRateLimit(qps float64, burst int) Option {
	return func(cfg *queueConfig) {
		cfg.globalQPS = qps
		cfg.globalBurst = burst
	}
}

// Stats is a point-in-time snapshot of queue counters.
type Stats struct {
	Enqueued           int64
	Coalesced          int64
	DirtyMarks         int64
	DirtyRequeues      int64
	Gets               int64
	Dones              int64
	UnknownDones       int64
	DelayedScheduled   int64
	DelayedFired       int64
	DebouncedScheduled int64
	RateLimitedCalls   int64
}

type keyState[K comparable] struct {
	key       K
	priority  int
	element   *list.Element
	executing bool
	dirty     bool
}

type timerEntry[K comparable] struct {
	id       uint64
	key      K
	timer    Timer
	debounce bool
}

// Queue is a priority-aware, coalescing reconcile work queue.
type Queue[K comparable] struct {
	mu   sync.Mutex
	cond *sync.Cond

	clock   Clock
	limiter RateLimiter[K]

	priorityCount   int
	weights         []int
	defaultPriority int
	balance         []int64

	states         map[K]*keyState[K]
	ready          []*list.List
	timers         map[uint64]*timerEntry[K]
	debounceTimers map[K]uint64
	nextTimerID    uint64

	readyCount     int
	executingCount int

	shuttingDown bool
	stopCh       chan struct{}
	stopOnce     sync.Once
	workerWG     sync.WaitGroup

	stats Stats
}

// NewQueue creates a queue with the supplied options.
func NewQueue[K comparable](options ...Option) *Queue[K] {
	cfg := defaultQueueConfig()
	for _, option := range options {
		option(&cfg)
	}
	if cfg.clock == nil {
		cfg.clock = SystemClock{}
	}

	levels := cfg.priorityLevels
	if levels < 1 {
		levels = 3
	}
	weights := make([]int, levels)
	for i := 0; i < levels; i++ {
		weights[i] = 1
		if i < len(cfg.priorityWeights) && cfg.priorityWeights[i] > 0 {
			weights[i] = cfg.priorityWeights[i]
		}
	}
	defaultPriority := cfg.defaultPriority
	if defaultPriority < 0 || defaultPriority >= levels {
		defaultPriority = levels / 2
	}
	if cfg.backoffBase <= 0 {
		cfg.backoffBase = 10 * time.Millisecond
	}
	if cfg.backoffMax < cfg.backoffBase {
		cfg.backoffMax = cfg.backoffBase
	}
	if cfg.backoffFactor <= 1 {
		cfg.backoffFactor = 2
	}

	q := &Queue[K]{
		clock:           cfg.clock,
		priorityCount:   levels,
		weights:         weights,
		defaultPriority: defaultPriority,
		balance:         make([]int64, levels),
		states:          make(map[K]*keyState[K]),
		ready:           make([]*list.List, levels),
		timers:          make(map[uint64]*timerEntry[K]),
		debounceTimers:  make(map[K]uint64),
		stopCh:          make(chan struct{}),
	}
	for i := range q.ready {
		q.ready[i] = list.New()
	}
	q.cond = sync.NewCond(&q.mu)

	backoff := NewExponentialBackoff[K](cfg.backoffBase, cfg.backoffMax, cfg.backoffFactor)
	var bucket *TokenBucket
	if cfg.globalQPS > 0 {
		bucket = NewTokenBucket(cfg.clock, cfg.globalQPS, cfg.globalBurst)
	}
	q.limiter = NewCombinedRateLimiter[K](backoff, bucket)

	return q
}

// Handler reconciles one key. The returned error is available to Run callers;
// RunReconcile can automatically apply rate-limited requeue and Forget.
type Handler[K comparable] func(ctx context.Context, key K) error

// Len returns the number of keys currently waiting in ready priority queues.
func (q *Queue[K]) Len() int {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.readyCount
}

// PriorityLen returns the number of ready keys at one priority level.
func (q *Queue[K]) PriorityLen(priority int) int {
	q.mu.Lock()
	defer q.mu.Unlock()
	if priority < 0 || priority >= q.priorityCount {
		return 0
	}
	return q.ready[priority].Len()
}

// Executing returns the number of keys currently leased to workers.
func (q *Queue[K]) Executing() int {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.executingCount
}

// PendingTimers returns the number of active delayed/debounced timers.
func (q *Queue[K]) PendingTimers() int {
	q.mu.Lock()
	defer q.mu.Unlock()
	return len(q.timers)
}

// Stats returns a copy of queue counters.
func (q *Queue[K]) Stats() Stats {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.stats
}

// ShutdownStarted reports whether Shutdown or ShutdownWithDrain has begun.
func (q *Queue[K]) ShutdownStarted() bool {
	q.mu.Lock()
	defer q.mu.Unlock()
	return q.shuttingDown
}

// FailureCount returns the current per-key exponential failure count.
func (q *Queue[K]) FailureCount(key K) int {
	if limiter, ok := q.limiter.(*CombinedRateLimiter[K]); ok {
		return limiter.backoff.FailureCount(key)
	}
	return 0
}

func (q *Queue[K]) clampPriority(priority int) int {
	if priority < 0 {
		return PriorityLow
	}
	if priority >= q.priorityCount {
		return q.priorityCount - 1
	}
	return priority
}

// Add enqueues key at the default priority. It is safe for concurrent use.
// Duplicate Adds while the key is already queued are coalesced. An Add while
// the key is executing marks it dirty for one post-Done re-enqueue.
func (q *Queue[K]) Add(key K) {
	q.add(key, q.defaultPriority, false)
}

// AddWithPriority enqueues key at an explicit priority. Repeated Adds to an
// already queued key coalesce; an explicit priority moves the queued key to
// that level.
func (q *Queue[K]) AddWithPriority(key K, priority int) {
	q.add(key, q.clampPriority(priority), true)
}

func (q *Queue[K]) add(key K, priority int, explicit bool) {
	q.mu.Lock()
	defer q.mu.Unlock()
	q.addLocked(key, priority, explicit)
	q.cond.Signal()
}

func (q *Queue[K]) addLocked(key K, priority int, explicit bool) *keyState[K] {
	state := q.states[key]
	if state == nil {
		state = &keyState[K]{key: key, priority: priority}
		q.states[key] = state
		q.pushReadyLocked(state)
		q.stats.Enqueued++
		return state
	}

	if state.executing {
		state.dirty = true
		q.stats.DirtyMarks++
		if explicit {
			state.priority = priority
		}
		return state
	}

	if state.element != nil {
		q.stats.Coalesced++
		if explicit && state.priority != priority {
			q.moveReadyLocked(state, priority)
		}
		return state
	}

	if explicit {
		state.priority = priority
	}
	q.pushReadyLocked(state)
	q.stats.Enqueued++
	return state
}

func (q *Queue[K]) pushReadyLocked(state *keyState[K]) {
	state.priority = q.clampPriority(state.priority)
	state.element = q.ready[state.priority].PushBack(state)
	q.readyCount++
}

func (q *Queue[K]) moveReadyLocked(state *keyState[K], priority int) {
	q.ready[state.priority].Remove(state.element)
	q.readyCount--
	state.element = nil
	state.priority = priority
	q.pushReadyLocked(state)
}

// Get blocks until a ready key is available or the queue has shut down and is
// empty. The boolean is false when no key remains and shutdown has started.
func (q *Queue[K]) Get() (key K, ok bool) {
	key, _, ok = q.GetWithPriority()
	return key, ok
}

// GetWithPriority is Get plus the selected priority level.
func (q *Queue[K]) GetWithPriority() (key K, priority int, ok bool) {
	q.mu.Lock()
	defer q.mu.Unlock()

	for q.readyCount == 0 {
		if q.shuttingDown {
			var zero K
			return zero, 0, false
		}
		q.cond.Wait()
	}
	return q.popReadyLocked()
}

func (q *Queue[K]) popReadyLocked() (K, int, bool) {
	element := q.pickReadyElementLocked()
	if element == nil {
		var zero K
		return zero, 0, false
	}
	state := element.Value.(*keyState[K])
	priority := state.priority

	q.ready[priority].Remove(element)
	state.element = nil
	q.readyCount--
	state.executing = true
	q.executingCount++
	q.stats.Gets++

	return state.key, priority, true
}

// pickReadyElementLocked implements weighted deficit round-robin across
// non-empty priority levels. Weights are added to active balances on each
// selection and the chosen level consumes the sum of active weights. This
// gives weighted throughput while guaranteeing lower levels a bounded turn
// instead of strict-priority starvation.
func (q *Queue[K]) pickReadyElementLocked() *list.Element {
	active := make([]int, 0, q.priorityCount)
	totalWeight := int64(0)
	for priority, queue := range q.ready {
		if queue.Len() > 0 {
			active = append(active, priority)
			totalWeight += int64(q.weights[priority])
		}
	}
	if len(active) == 0 {
		return nil
	}

	for _, priority := range active {
		q.balance[priority] += int64(q.weights[priority])
	}

	chosen := active[0]
	best := q.balance[chosen]
	for _, priority := range active[1:] {
		if q.balance[priority] > best ||
			(q.balance[priority] == best && priority > chosen) {
			chosen = priority
			best = q.balance[priority]
		}
	}

	q.balance[chosen] -= totalWeight
	return q.ready[chosen].Front()
}

// Done marks key's execution lease complete. If Add was called while the key
// was executing, the dirty marker causes exactly one immediate re-enqueue.
// Every Get must be paired with exactly one Done.
func (q *Queue[K]) Done(key K) {
	q.mu.Lock()
	defer q.mu.Unlock()

	state := q.states[key]
	if state == nil || !state.executing {
		q.stats.UnknownDones++
		q.cond.Broadcast()
		return
	}

	state.executing = false
	q.executingCount--
	q.stats.Dones++

	if state.dirty {
		state.dirty = false
		q.stats.DirtyRequeues++
		q.pushReadyLocked(state)
	}
	q.cond.Broadcast()
}

// AddAfter schedules an Add after delay. A non-positive delay is equivalent
// to Add. The timer is driven by the injected Clock.
func (q *Queue[K]) AddAfter(key K, delay time.Duration) {
	if delay <= 0 {
		q.Add(key)
		return
	}

	q.mu.Lock()
	q.nextTimerID++
	id := q.nextTimerID
	entry := &timerEntry[K]{id: id, key: key}
	entry.timer = q.clock.AfterFunc(delay, func() { q.fireTimer(id, key) })
	q.timers[id] = entry
	q.stats.DelayedScheduled++
	q.mu.Unlock()
}

// AddDebounced coalesces a burst of calls for the same key: each call cancels
// the previous pending debounce timer and starts a new one. The key is added
// once after delay elapses without another AddDebounced call.
func (q *Queue[K]) AddDebounced(key K, delay time.Duration) {
	if delay <= 0 {
		q.Add(key)
		return
	}

	q.mu.Lock()
	if oldID, exists := q.debounceTimers[key]; exists {
		if oldEntry := q.timers[oldID]; oldEntry != nil {
			_ = oldEntry.timer.Stop()
			delete(q.timers, oldID)
		}
		delete(q.debounceTimers, key)
	}

	q.nextTimerID++
	id := q.nextTimerID
	entry := &timerEntry[K]{id: id, key: key, debounce: true}
	entry.timer = q.clock.AfterFunc(delay, func() { q.fireTimer(id, key) })
	q.timers[id] = entry
	q.debounceTimers[key] = id
	q.stats.DebouncedScheduled++
	q.mu.Unlock()
}

func (q *Queue[K]) fireTimer(id uint64, key K) {
	q.mu.Lock()
	entry, exists := q.timers[id]
	if !exists {
		q.mu.Unlock()
		return
	}
	delete(q.timers, id)
	if entry.debounce && q.debounceTimers[key] == id {
		delete(q.debounceTimers, key)
	}
	q.stats.DelayedFired++
	q.addLocked(key, q.defaultPriority, false)
	q.cond.Broadcast()
	q.mu.Unlock()
}

// AddRateLimited schedules key after the larger of its per-key exponential
// backoff delay and the global token-bucket delay.
func (q *Queue[K]) AddRateLimited(key K) {
	delay := q.limiter.When(key)
	q.mu.Lock()
	q.stats.RateLimitedCalls++
	q.mu.Unlock()
	q.AddAfter(key, delay)
}

// Forget resets the per-key failure/backoff state. It does not remove a key
// that is already queued or executing.
func (q *Queue[K]) Forget(key K) {
	q.limiter.Forget(key)
}

// Shutdown marks the queue shutting down and wakes blocked Get calls. Ready
// keys are still returned by Get; Shutdown does not wait for workers.
func (q *Queue[K]) Shutdown() {
	q.mu.Lock()
	q.shuttingDown = true
	q.stopOnce.Do(func() { close(q.stopCh) })
	q.cond.Broadcast()
	q.mu.Unlock()
}

// ShutdownWithDrain cancels pending timers by promoting their keys to the
// ready queues, signals shutdown, and waits until all ready and executing
// work and all registered Run workers have exited. The context bounds the
// wait; a timeout returns ctx.Err but does not force-abort work.
func (q *Queue[K]) ShutdownWithDrain(ctx context.Context) error {
	if ctx == nil {
		ctx = context.Background()
	}

	q.mu.Lock()
	q.shuttingDown = true
	q.stopOnce.Do(func() { close(q.stopCh) })
	q.flushTimersLocked()
	q.cond.Broadcast()
	q.mu.Unlock()

	drainComplete := make(chan struct{})
	go func() {
		q.mu.Lock()
		for !q.drainedLocked() {
			q.cond.Wait()
		}
		q.mu.Unlock()
		q.workerWG.Wait()
		close(drainComplete)
	}()

	ctxWatcherDone := make(chan struct{})
	go func() {
		select {
		case <-ctx.Done():
			q.cond.Broadcast()
		case <-ctxWatcherDone:
		}
	}()

	for {
		select {
		case <-drainComplete:
			close(ctxWatcherDone)
			return nil
		default:
		}

		select {
		case <-drainComplete:
			close(ctxWatcherDone)
			return nil
		case <-ctx.Done():
			select {
			case <-drainComplete:
				close(ctxWatcherDone)
				return nil
			default:
				close(ctxWatcherDone)
				return ctx.Err()
			}
		}
	}
}

func (q *Queue[K]) drainedLocked() bool {
	return q.readyCount == 0 && q.executingCount == 0 && len(q.timers) == 0
}

func (q *Queue[K]) flushTimersLocked() {
	for id, entry := range q.timers {
		if entry.timer != nil {
			_ = entry.timer.Stop()
		}
		delete(q.timers, id)
		if q.debounceTimers[entry.key] == id {
			delete(q.debounceTimers, entry.key)
		}
		q.addLocked(entry.key, q.defaultPriority, false)
	}
	for key := range q.debounceTimers {
		delete(q.debounceTimers, key)
	}
}

// Run starts workers and blocks until the parent context is canceled or the
// queue is shut down. When the parent context is canceled, Run calls Shutdown;
// queued keys are still drained by workers before they exit. Handler errors
// are returned to Run and not automatically retried; use RunReconcile for
// built-in rate-limited reconciliation.
func (q *Queue[K]) Run(ctx context.Context, workerCount int, handler Handler[K]) error {
	if ctx == nil {
		ctx = context.Background()
	}
	if workerCount < 1 {
		workerCount = 1
	}
	if handler == nil {
		return errors.New("workqueue: nil reconcile handler")
	}

	runCtx, cancel := context.WithCancel(ctx)
	defer cancel()

	q.workerWG.Add(workerCount)
	for i := 0; i < workerCount; i++ {
		go func() {
			defer q.workerWG.Done()
			for {
				key, ok := q.Get()
				if !ok {
					return
				}
				func() {
					defer q.Done(key)
					_ = handler(runCtx, key)
				}()
			}
		}()
	}

	select {
	case <-ctx.Done():
		q.Shutdown()
	case <-q.stopCh:
	}

	q.workerWG.Wait()
	return ctx.Err()
}

// RunReconcile runs workers with automatic reconciliation policy: a non-nil
// handler error causes AddRateLimited, while success calls Forget. The queue
// still pairs every Get with Done.
func (q *Queue[K]) RunReconcile(ctx context.Context, workerCount int, reconcile func(context.Context, K) error) error {
	handler := func(ctx context.Context, key K) error {
		err := reconcile(ctx, key)
		if err != nil {
			q.AddRateLimited(key)
			return err
		}
		q.Forget(key)
		return nil
	}
	return q.Run(ctx, workerCount, handler)
}
