package quota

import (
	"fmt"
	"sort"
	"sync"

	"prescreen.local/ps-ce14ee4f3d/resource"
)

// charge records one pod's footprint against every quota that matched at
// admission time. Keeping the full per-pod breakdown makes updates and
// releases exact even when quotas are reconfigured later.
type charge struct {
	podUID string
	// perQuota maps quota name to the resources charged on that quota,
	// intersected with the quota's hard resource set.
	perQuota map[string]resource.ResourceList
}

type quotaState struct {
	quota ResourceQuota
	// used holds the running totals; it always equals the sum of all
	// charges referencing this quota.
	used resource.ResourceList
}

// Manager is the concurrency-safe quota transaction arbiter. Every mutating
// admission sequence runs inside one mutex critical section, which makes the
// check-and-charge operation linearizable: concurrent admitters can never
// oversell a quota and every successful reservation is balanced by exactly
// one release.
type Manager struct {
	mu     sync.Mutex
	quotas map[string]*quotaState
	pods   map[string]*charge
}

// NewManager creates an empty Manager.
func NewManager() *Manager {
	return &Manager{
		quotas: map[string]*quotaState{},
		pods:   map[string]*charge{},
	}
}

// AddQuota registers a new quota. Registering a name that already exists is an
// error: changing a quota's hard limits requires releasing the affected pods
// first and re-registering the quota, which keeps every stored total
// reconcilable with the live configuration.
func (m *Manager) AddQuota(q ResourceQuota) error {
	if q.Name == "" {
		return fmt.Errorf("%w: quota name is required", ErrUnknownQuota)
	}
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.quotas[q.Name]; ok {
		return fmt.Errorf("quota: quota %q already exists", q.Name)
	}
	m.quotas[q.Name] = &quotaState{quota: q, used: resource.ResourceList{}}
	return nil
}

// DeleteQuota removes a quota. It refuses while pods still hold charges
// against it so that reservations can never be silently abandoned.
func (m *Manager) DeleteQuota(name string) error {
	m.mu.Lock()
	defer m.mu.Unlock()
	if _, ok := m.quotas[name]; !ok {
		return fmt.Errorf("%w: %s", ErrUnknownQuota, name)
	}
	for _, c := range m.pods {
		if _, charged := c.perQuota[name]; charged {
			return fmt.Errorf("quota: cannot delete %s while pods hold reservations", name)
		}
	}
	delete(m.quotas, name)
	return nil
}

// QuotaNames returns registered quota names in stable order.
func (m *Manager) QuotaNames() []string {
	m.mu.Lock()
	defer m.mu.Unlock()
	names := make([]string, 0, len(m.quotas))
	for name := range m.quotas {
		names = append(names, name)
	}
	sort.Strings(names)
	return names
}

// Used returns a copy of the current consumption of one quota.
func (m *Manager) Used(quotaName string) (resource.ResourceList, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	state, ok := m.quotas[quotaName]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownQuota, quotaName)
	}
	return state.used.Clone(), nil
}

// Hard returns a copy of one quota's hard limits.
func (m *Manager) Hard(quotaName string) (resource.ResourceList, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	state, ok := m.quotas[quotaName]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownQuota, quotaName)
	}
	return state.quota.Hard.Clone(), nil
}

// Admit atomically evaluates every quota that matches the pod and reserves
// the pod's effective usage. Either every matching quota passes and is
// charged, or none of them changes (all-or-nothing transaction).
func (m *Manager) Admit(pod *resource.Pod) (Decision, error) {
	if pod == nil || pod.UID == "" {
		return Decision{}, fmt.Errorf("quota: pod with UID is required")
	}

	// Compute usage outside the lock; it depends only on the caller's pod.
	usage := podUsage(pod)
	if err := validateUsageNonNegative(usage); err != nil {
		return Decision{}, err
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	if _, exists := m.pods[pod.UID]; exists {
		return Decision{}, fmt.Errorf("%w: %s", ErrAlreadyAdmitted, pod.UID)
	}

	newCharge := &charge{podUID: pod.UID, perQuota: map[string]resource.ResourceList{}}
	matched := make([]string, 0)

	for name, state := range m.quotas {
		ok, err := Matches(state.quota, pod)
		if err != nil {
			return Decision{}, err
		}
		if !ok {
			continue
		}
		matched = append(matched, name)
		chargeForQuota := projectToHard(usage, state.quota.Hard)
		if reason, exceeded := firstExceeded(state.quota.Hard, state.used, chargeForQuota); exceeded {
			return Decision{Allowed: false, Matched: sortedCopy(matched), Reason: reason}, nil
		}
		newCharge.perQuota[name] = chargeForQuota
	}

	// All checks passed: commit the reservation everywhere.
	for name, charged := range newCharge.perQuota {
		m.quotas[name].used.Add(charged)
	}
	m.pods[pod.UID] = newCharge
	sort.Strings(matched)
	return Decision{Allowed: true, Matched: matched}, nil
}

// Update recomputes a pod's footprint and atomically applies the difference
// on every affected quota (including quotas newly matched or no longer
// matched after a scope change). A negative delta is always allowed; a
// positive delta still has to fit every hard limit. On rejection the ledger
// is left completely untouched.
func (m *Manager) Update(pod *resource.Pod) (Decision, error) {
	if pod == nil || pod.UID == "" {
		return Decision{}, fmt.Errorf("quota: pod with UID is required")
	}
	usage := podUsage(pod)
	if err := validateUsageNonNegative(usage); err != nil {
		return Decision{}, err
	}

	m.mu.Lock()
	defer m.mu.Unlock()

	old, ok := m.pods[pod.UID]
	if !ok {
		return Decision{}, fmt.Errorf("%w: %s", ErrUnknownPod, pod.UID)
	}

	newCharge := &charge{podUID: pod.UID, perQuota: map[string]resource.ResourceList{}}
	matched := make([]string, 0)
	for name, state := range m.quotas {
		matchOK, err := Matches(state.quota, pod)
		if err != nil {
			return Decision{}, err
		}
		if !matchOK {
			continue
		}
		matched = append(matched, name)
		next := projectToHard(usage, state.quota.Hard)
		prev := old.perQuota[name] // nil when the quota was not matched before.
		delta := subtract(next, prev)
		if reason, exceeded := firstExceeded(state.quota.Hard, state.used, delta); exceeded {
			return Decision{Allowed: false, Matched: sortedCopy(matched), Reason: reason}, nil
		}
		newCharge.perQuota[name] = next
	}

	// Commit: remove the old footprint, then add the new one, on all quotas.
	for name, charged := range old.perQuota {
		if state, ok := m.quotas[name]; ok {
			state.used = subtract(state.used, charged)
		}
	}
	for name, charged := range newCharge.perQuota {
		m.quotas[name].used.Add(charged)
	}
	m.pods[pod.UID] = newCharge
	sort.Strings(matched)
	return Decision{Allowed: true, Matched: matched}, nil
}

// Release removes every reservation held by the pod and returns the released
// footprint keyed by quota name. Releasing an unknown pod is an error so
// callers cannot silently lose track of their lifecycle.
func (m *Manager) Release(podUID string) (map[string]resource.ResourceList, error) {
	m.mu.Lock()
	defer m.mu.Unlock()
	c, ok := m.pods[podUID]
	if !ok {
		return nil, fmt.Errorf("%w: %s", ErrUnknownPod, podUID)
	}
	released := make(map[string]resource.ResourceList, len(c.perQuota))
	for name, charged := range c.perQuota {
		if state, ok := m.quotas[name]; ok {
			state.used = subtract(state.used, charged)
		}
		released[name] = charged.Clone()
	}
	delete(m.pods, podUID)
	return released, nil
}

// Admitted reports whether a pod currently holds a reservation.
func (m *Manager) Admitted(podUID string) bool {
	m.mu.Lock()
	defer m.mu.Unlock()
	_, ok := m.pods[podUID]
	return ok
}

// LedgerConsistent verifies the conservation invariant: for every quota the
// running total must equal the exact sum of all per-pod charges, and every
// charged quota must still exist. Non-negative usage is checked as well.
// Tests use this after stress runs to prove there is no leak or drift.
func (m *Manager) LedgerConsistent() bool {
	m.mu.Lock()
	defer m.mu.Unlock()

	recomputed := map[string]resource.ResourceList{}
	for _, c := range m.pods {
		for name, charged := range c.perQuota {
			if _, ok := m.quotas[name]; !ok {
				return false
			}
			if _, ok := recomputed[name]; !ok {
				recomputed[name] = resource.ResourceList{}
			}
			recomputed[name].Add(charged)
		}
	}
	for name, state := range m.quotas {
		expected := recomputed[name]
		if expected == nil {
			expected = resource.ResourceList{}
		}
		if !state.used.Equal(expected) {
			return false
		}
		for _, q := range state.used {
			if q.Sign() < 0 {
				return false
			}
		}
	}
	return true
}

// podUsage assembles the resource keys a quota may constrain: effective
// requests and limits plus the pod count.
func podUsage(pod *resource.Pod) resource.ResourceList {
	usage := resource.ResourceList{}
	usage.Add(resource.EffectivePodRequests(pod))
	for name, q := range resource.EffectivePodLimits(pod) {
		usage[resource.ResourceName("limits."+name)] = q
	}
	for name, q := range resource.EffectivePodRequests(pod) {
		usage[resource.ResourceName("requests."+name)] = q
	}
	usage[resource.Pods] = resource.FromInt(1)
	return usage
}

// projectToHard keeps only usage entries for resources present in the quota's
// hard list, using the hard list's key spelling.
func projectToHard(usage, hard resource.ResourceList) resource.ResourceList {
	out := resource.ResourceList{}
	for name := range hard {
		if q, ok := usage[name]; ok {
			out[name] = q
		}
	}
	return out
}

// firstExceeded checks whether applying delta to used crosses any hard bound.
// Negative deltas never fail; resources absent from hard are unconstrained.
func firstExceeded(hard, used, delta resource.ResourceList) (string, bool) {
	for name, limit := range hard {
		change, ok := delta[name]
		if !ok || change.Sign() <= 0 {
			continue
		}
		next := used.Get(name).Add(change)
		if next.Cmp(limit) > 0 {
			return fmt.Sprintf("quota hard limit %s exceeded: used %s + %s > hard %s",
				name, used.Get(name).String(), change.String(), limit.String()), true
		}
	}
	return "", false
}

func subtract(a, b resource.ResourceList) resource.ResourceList {
	out := a.Clone()
	for name, q := range b {
		if current, ok := out[name]; ok {
			out[name] = current.Sub(q)
		} else {
			out[name] = resource.Zero().Sub(q)
		}
		if out[name].Sign() == 0 {
			delete(out, name)
		}
	}
	return out
}

// validateUsageNonNegative rejects malformed pods carrying negative resource
// quantities, which could otherwise corrupt the quota totals.
func validateUsageNonNegative(usage resource.ResourceList) error {
	for name, q := range usage {
		if q.Sign() < 0 {
			return fmt.Errorf("quota: negative usage for %s is not allowed", name)
		}
	}
	return nil
}

func sortedCopy(in []string) []string {
	out := append([]string(nil), in...)
	sort.Strings(out)
	return out
}
