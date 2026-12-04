package pdb

import (
	"fmt"
	"sort"
	"sync"
	"time"
)

// disruptedEntry tracks one admitted eviction whose pod has not yet been
// observed as deleted. Exempt entries were admitted by AlwaysAllow and do not
// consume a budget slot.
type disruptedEntry struct {
	admittedAt time.Time
	exempt     bool
}

type budgetState struct {
	spec          *PodDisruptionBudgetSpec
	disruptedPods map[string]disruptedEntry
}

// Manager is an embeddable, thread-safe PDB budget store and eviction
// adjudicator. All decisions are made under a single mutex, which together
// with pod ResourceVersion preconditions provides the atomic transaction
// semantics required under concurrent eviction storms.
type Manager struct {
	mu            sync.Mutex
	pods          map[string]*Pod
	budgets       map[string]*budgetState
	clock         Clock
	scaleResolver ScaleResolver
	disruptedTTL  time.Duration
}

// Option configures a Manager at construction time.
type Option func(*Manager)

// WithClock injects a custom Clock, primarily for deterministic tests.
func WithClock(clock Clock) Option {
	return func(m *Manager) { m.clock = clock }
}

// WithScaleResolver supplies controller scale information used to derive
// expectedPods while a Deployment/StatefulSet scale has not fully materialized.
func WithScaleResolver(resolver ScaleResolver) Option {
	return func(m *Manager) { m.scaleResolver = resolver }
}

// WithDisruptedTTL overrides the default 2-minute stale eviction timeout.
func WithDisruptedTTL(ttl time.Duration) Option {
	return func(m *Manager) { m.disruptedTTL = ttl }
}

// NewManager creates an empty Manager.
func NewManager(options ...Option) *Manager {
	m := &Manager{
		pods:         make(map[string]*Pod),
		budgets:      make(map[string]*budgetState),
		clock:        realClock{},
		disruptedTTL: MaxDisruptedPodAge,
	}
	for _, option := range options {
		option(m)
	}
	return m
}

// MapScaleResolver is a ScaleResolver backed by an in-memory map keyed by
// controller owner UID.
type MapScaleResolver struct {
	mu     sync.RWMutex
	scales map[string]ControllerScale
}

// NewMapScaleResolver builds an empty MapScaleResolver.
func NewMapScaleResolver() *MapScaleResolver {
	return &MapScaleResolver{scales: make(map[string]ControllerScale)}
}

// Set records (or replaces) the desired scale of one controller.
func (r *MapScaleResolver) Set(controllerUID string, scale ControllerScale) {
	r.mu.Lock()
	defer r.mu.Unlock()
	r.scales[controllerUID] = scale
}

// ResolveScale implements ScaleResolver.
func (r *MapScaleResolver) ResolveScale(owner OwnerReference) (ControllerScale, error) {
	r.mu.RLock()
	defer r.mu.RUnlock()
	scale, ok := r.scales[owner.UID]
	if !ok {
		return ControllerScale{}, fmt.Errorf("pdb: no scale recorded for controller %q", owner.UID)
	}
	return scale, nil
}

func podKey(namespace, name string) string { return namespace + "/" + name }

func pdbKey(namespace, name string) string { return namespace + "/" + name }

// UpsertPDB validates and stores (or replaces) a PDB.
func (m *Manager) UpsertPDB(spec PodDisruptionBudgetSpec) error {
	if err := validateSpec(&spec); err != nil {
		return err
	}
	normalized := normalizeSpec(&spec)

	m.mu.Lock()
	defer m.mu.Unlock()
	key := pdbKey(normalized.Namespace, normalized.Name)
	if existing, ok := m.budgets[key]; ok {
		existing.spec = normalized
		return nil
	}
	m.budgets[key] = &budgetState{
		spec:          normalized,
		disruptedPods: make(map[string]disruptedEntry),
	}
	return nil
}

// DeletePDB removes a PDB. Its in-flight disruption records are discarded.
func (m *Manager) DeletePDB(namespace, name string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	delete(m.budgets, pdbKey(namespace, name))
}

// UpsertPod stores (or replaces) a pod.
func (m *Manager) UpsertPod(pod *Pod) {
	if pod == nil {
		return
	}
	stored := *pod
	m.mu.Lock()
	defer m.mu.Unlock()
	m.pods[podKey(stored.Namespace, stored.Name)] = &stored
}

// DeletePod removes a pod and reclaims every disruption record referencing it.
func (m *Manager) DeletePod(namespace, name string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	key := podKey(namespace, name)
	pod, ok := m.pods[key]
	if ok {
		m.removeDisruptionRecords(pod.UID)
	}
	delete(m.pods, key)
}

// MarkPodDeleted is the controller-side notification that an evicted pod has
// finally been removed from the API, releasing its budget slot immediately
// instead of waiting for the 2-minute safety timeout.
func (m *Manager) MarkPodDeleted(podUID string) {
	m.mu.Lock()
	defer m.mu.Unlock()
	m.removeDisruptionRecords(podUID)
}

func (m *Manager) removeDisruptionRecords(podUID string) {
	for _, state := range m.budgets {
		delete(state.disruptedPods, podUID)
	}
}

// ListPods returns copies of all currently stored pods.
func (m *Manager) ListPods() []*Pod {
	m.mu.Lock()
	defer m.mu.Unlock()
	pods := make([]*Pod, 0, len(m.pods))
	for _, pod := range m.pods {
		copied := *pod
		pods = append(pods, &copied)
	}
	sort.Slice(pods, func(i, j int) bool {
		return podKey(pods[i].Namespace, pods[i].Name) < podKey(pods[j].Namespace, pods[j].Name)
	})
	return pods
}

// Adjudicate evaluates one eviction request atomically. On success the returned
// Decision is non-nil; budget or overlap failures return a sentinel error.
func (m *Manager) Adjudicate(req *EvictionRequest) (*Decision, error) {
	if req == nil {
		return nil, fmt.Errorf("pdb: nil eviction request")
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	now := m.clock.Now()
	key := podKey(req.Namespace, req.PodName)
	pod, ok := m.pods[key]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrPodNotFound, key)
	}
	if req.PodResourceVersion != "" && req.PodResourceVersion != pod.ResourceVersion {
		return nil, fmt.Errorf("%w: pod %s expected version %q, got %q",
			ErrConflict, key, req.PodResourceVersion, pod.ResourceVersion)
	}
	if pod.NodeName == "" {
		return nil, fmt.Errorf("%w: %s", ErrPodNotScheduled, key)
	}

	// A pod already being deleted accepts further eviction calls idempotently,
	// mirroring the eviction REST handler.
	if pod.IsDeleting() {
		return &Decision{Allowed: true, PodUID: pod.UID, Idempotent: true}, nil
	}

	matched, err := m.matchBudgets(pod)
	if err != nil {
		return nil, err
	}
	if len(matched) == 0 {
		return &Decision{Allowed: true, PodUID: pod.UID}, nil
	}

	state := matched[0]
	m.pruneStale(state, now)
	status, err := m.computeStatus(state, now)
	if err != nil {
		return nil, err
	}

	runningUnready := pod.Phase == PodRunning && !pod.Ready

	// AlwaysAllow: Running-but-not-Ready pods never block on the budget.
	exempt := runningUnready && state.spec.UnhealthyPolicy == AlwaysAllow
	if exempt {
		if _, tracked := state.disruptedPods[pod.UID]; !tracked {
			state.disruptedPods[pod.UID] = disruptedEntry{admittedAt: now, exempt: true}
		}
		return &Decision{
			Allowed: true,
			PodUID:  pod.UID,
			PDBName: state.spec.Name,
			Exempt:  true,
		}, nil
	}

	// Repeated eviction of the same in-flight pod is admitted without deducting
	// a second slot.
	if _, tracked := state.disruptedPods[pod.UID]; tracked {
		return &Decision{
			Allowed:    true,
			PodUID:     pod.UID,
			PDBName:    state.spec.Name,
			Idempotent: true,
		}, nil
	}

	// DisruptionsAllowed is derived from healthy counts and therefore does not
	// itself reflect admitted-but-still-present in-flight pods. Subtract every
	// budget-consuming in-flight record to obtain the true remaining capacity:
	// this is the same decrement the upstream admission path performs.
	available := status.DisruptionsAllowed - m.countBudgetInflight(state)
	if available <= 0 {
		return nil, fmt.Errorf("%w: pdb %s has %d slot(s) remaining",
			ErrBudgetExhausted, state.spec.Name, maxInt(available, 0))
	}

	state.disruptedPods[pod.UID] = disruptedEntry{admittedAt: now}
	return &Decision{
		Allowed: true,
		PodUID:  pod.UID,
		PDBName: state.spec.Name,
	}, nil
}

// Status computes a snapshot of one PDB's observed budget state.
func (m *Manager) Status(namespace, name string) (*PDBStatus, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	state, ok := m.budgets[pdbKey(namespace, name)]
	if !ok {
		return nil, fmt.Errorf("pdb: budget %s not found", pdbKey(namespace, name))
	}
	now := m.clock.Now()
	m.pruneStale(state, now)
	return m.computeStatus(state, now)
}

func (m *Manager) matchBudgets(pod *Pod) ([]*budgetState, error) {
	keys := make([]string, 0, len(m.budgets))
	for key := range m.budgets {
		keys = append(keys, key)
	}
	sort.Strings(keys)

	var matched []*budgetState
	for _, key := range keys {
		state := m.budgets[key]
		if state.spec.Namespace != pod.Namespace {
			continue
		}
		ok, err := state.spec.Selector.Matches(pod.Labels)
		if err != nil {
			return nil, err
		}
		if ok {
			matched = append(matched, state)
		}
	}
	if len(matched) > 1 {
		names := make([]string, 0, len(matched))
		for _, state := range matched {
			names = append(names, state.spec.Name)
		}
		return nil, fmt.Errorf("%w: pod %s is selected by %v", ErrMultiplePDBs, pod.UID, names)
	}
	return matched, nil
}

// pruneStale reclaims disruption records for pods that vanished, terminated or
// started deleting, and records older than the 2-minute safety timeout. This
// mirrors upstream disruption-controller behavior and prevents deadlocks when
// an eviction is admitted but the pod object is never removed.
func (m *Manager) pruneStale(state *budgetState, now time.Time) {
	for podUID, entry := range state.disruptedPods {
		pod, exists := m.podByUID(podUID)
		if !exists || pod.IsTerminal() || pod.IsDeleting() || now.Sub(entry.admittedAt) > m.disruptedTTL {
			delete(state.disruptedPods, podUID)
		}
	}
}

func (m *Manager) podByUID(uid string) (*Pod, bool) {
	for _, pod := range m.pods {
		if pod.UID == uid {
			return pod, true
		}
	}
	return nil, false
}

func (m *Manager) countBudgetInflight(state *budgetState) int {
	count := 0
	for _, entry := range state.disruptedPods {
		if !entry.exempt {
			count++
		}
	}
	return count
}

func (m *Manager) matchingPods(state *budgetState) []*Pod {
	var pods []*Pod
	for _, pod := range m.pods {
		if pod.Namespace != state.spec.Namespace {
			continue
		}
		ok, err := state.spec.Selector.Matches(pod.Labels)
		if err != nil || !ok {
			continue
		}
		pods = append(pods, pod)
	}
	return pods
}

// computeStatus derives expectedPods, currentHealthy, desiredHealthy and
// disruptionsAllowed = max(0, currentHealthy - desiredHealthy).
func (m *Manager) computeStatus(state *budgetState, now time.Time) (*PDBStatus, error) {
	pods := m.matchingPods(state)
	expected := m.expectedPods(pods)

	currentHealthy := 0
	for _, pod := range pods {
		if pod.Ready && !pod.IsTerminal() && !pod.IsDeleting() {
			currentHealthy++
		}
	}

	desired, err := desiredHealthy(state.spec, expected)
	if err != nil {
		return nil, err
	}

	disruptionsAllowed := currentHealthy - desired
	if disruptionsAllowed < 0 {
		disruptionsAllowed = 0
	}

	disrupted := make(map[string]time.Time, len(state.disruptedPods))
	for uid, entry := range state.disruptedPods {
		disrupted[uid] = entry.admittedAt
	}

	return &PDBStatus{
		DisruptedPods:      disrupted,
		DisruptionsAllowed: disruptionsAllowed,
		CurrentHealthy:     currentHealthy,
		DesiredHealthy:     desired,
		ExpectedPods:       expected,
		ResourceVersion:    state.spec.ResourceVersion,
	}, nil
}

// expectedPods starts from the number of selected pods and, when the
// controlling workload's scale is known and larger, takes that scale instead.
// The max() guard preserves budget protection during scale-up before the new
// pods have been created or observed.
func (m *Manager) expectedPods(matching []*Pod) int {
	count := len(matching)
	if m.scaleResolver == nil {
		return count
	}
	owner, ok := controllerOwner(matching)
	if !ok {
		return count
	}
	scale, err := m.scaleResolver.ResolveScale(owner)
	if err != nil {
		return count
	}
	if scale.Replicas > count {
		return scale.Replicas
	}
	return count
}

// controllerOwner returns the controller owner shared by the selected pods.
// Returning false means no single workload owns the set, in which case the pod
// count alone is authoritative (upstream behavior for orphaned pods).
func controllerOwner(pods []*Pod) (OwnerReference, bool) {
	for _, pod := range pods {
		for _, owner := range pod.OwnerReferences {
			if owner.Controller {
				return owner, true
			}
		}
	}
	return OwnerReference{}, false
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}
