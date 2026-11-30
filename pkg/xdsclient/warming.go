package xdsclient

// The warming state machine.
//
// Each resource name has up to two slots:
//
//   - active:  the version currently serving traffic (nil for leaves that
//              have never been ready, or for LDS/CDS whose dependencies are
//              still missing).
//   - warming: the newest accepted version whose dependencies are not yet all
//              active. Replacing a warming resource overwrites this slot so
//              only the freshest version waits.
//
// RDS and EDS resources have no outgoing dependencies, so they activate
// immediately. LDS depends on RDS (and transitively on the clusters the
// routes reference); CDS depends on EDS. Once every dependency is active the
// warming resource is promoted atomically and replaces the active version.

// dependenciesReadyLocked reports whether every dependency of r is currently
// active. Missing references do not fail validation - they keep the resource
// warming, mirroring Envoy's behavior. Caller holds m.mu.
func (m *Manager) dependenciesReadyLocked(r *Resource) bool {
	switch r.Type {
	case LDS:
		for _, routeName := range r.RouteConfigNames {
			if _, ok := m.stores[RDS].active[routeName]; !ok {
				return false
			}
		}
		// Transitive check: every cluster referenced by a referenced route
		// must itself be active before the listener may serve.
		for _, routeName := range r.RouteConfigNames {
			route := m.stores[RDS].active[routeName]
			if route == nil {
				return false
			}
			for _, clusterName := range route.resource.ClusterNames {
				if _, ok := m.stores[CDS].active[clusterName]; !ok {
					return false
				}
			}
		}
		return true
	case CDS:
		if r.EDSClusterName == "" {
			return true
		}
		_, ok := m.stores[EDS].active[r.EDSClusterName]
		return ok
	case RDS, EDS:
		return true
	default:
		return false
	}
}

// upsertLocked stores r in the warming slot (cancelling any previous TTL
// timer for that slot) and arms its TTL timer. Caller holds m.mu.
func (m *Manager) upsertLocked(t ResourceType, r *Resource) {
	store := m.stores[t]
	if old := store.warming[r.Name]; old != nil {
		cancelTimer(old)
	}
	e := &entry{resource: r}
	store.warming[r.Name] = e
	m.scheduleTTLLocked(t, r.Name, e)
}

// dropResourceLocked removes every slot for name and cancels its timers.
// Caller holds m.mu.
func (m *Manager) dropResource(t ResourceType, name string) {
	m.dropResourceLocked(t, name)
}

func (m *Manager) dropResourceLocked(t ResourceType, name string) {
	store := m.stores[t]
	if e := store.warming[name]; e != nil {
		cancelTimer(e)
		delete(store.warming, name)
	}
	if e := store.active[name]; e != nil {
		cancelTimer(e)
		delete(store.active, name)
	}
}

func cancelTimer(e *entry) {
	if e.timer != nil {
		e.timer.Stop()
		e.timer = nil
	}
}

// scheduleTTLLocked arms the expiration timer for e when its resource has a
// positive TTL. The generation guard makes a stale timer a no-op after the
// slot has been replaced or its timer was reset by a heartbeat. Caller holds
// m.mu.
func (m *Manager) scheduleTTLLocked(t ResourceType, name string, e *entry) {
	cancelTimer(e)
	ttl := e.resource.TTL
	if ttl <= 0 {
		return
	}
	e.timerGen++
	gen := e.timerGen
	e.timer = m.clock.AfterFunc(ttl, func() {
		m.onTTLExpired(t, name, gen)
	})
}

func (m *Manager) onTTLExpired(t ResourceType, name string, gen uint64) {
	m.mu.Lock()
	defer m.mu.Unlock()
	store := m.stores[t]
	e := store.active[name]
	if e == nil || e.timerGen != gen {
		e = store.warming[name]
		if e == nil || e.timerGen != gen {
			return
		}
	}
	m.dropResourceLocked(t, name)
	m.stats.TTLEvictions++
	// Removing a dependency can demote or unblock other resources.
	m.recomputeAll()
}

// recomputeAll runs one fixpoint pass over the warming slots. Leaves first
// (EDS, RDS) so a single pass cascades promotions through CDS and LDS; the
// outer loop keeps going until no slot changes, making the whole evaluation
// atomic with respect to callers (the mutex is held throughout).
func (m *Manager) recomputeAll() {
	for progress := true; progress; {
		progress = false
		for _, t := range allTypes {
			store := m.stores[t]
			for name, e := range store.warming {
				if m.dependenciesReadyLocked(e.resource) {
					if old := store.active[name]; old != nil {
						cancelTimer(old)
					}
					store.active[name] = e
					delete(store.warming, name)
					m.stats.Promotions++
					progress = true
				}
			}
		}
	}

	// A dependency can disappear (TTL eviction or explicit removal): an
	// active LDS/CDS whose dependencies no longer hold falls back to warming
	// instead of serving a broken configuration. Leaf types never demote.
	for _, t := range []ResourceType{CDS, LDS} {
		store := m.stores[t]
		for name, e := range store.active {
			if m.dependenciesReadyLocked(e.resource) {
				continue
			}
			if _, alreadyWarming := store.warming[name]; !alreadyWarming {
				store.warming[name] = e
			}
			delete(store.active, name)
		}
	}
}

// activeResourceLocked returns a clone of the active resource or nil.
func (m *Manager) activeResourceLocked(t ResourceType, name string) *Resource {
	if e := m.stores[t].active[name]; e != nil {
		return e.resource.Clone()
	}
	return nil
}

// heldResourceLocked returns a clone from the active slot, falling back to
// the warming slot.
func (m *Manager) heldResourceLocked(t ResourceType, name string) *Resource {
	store := m.stores[t]
	if e := store.active[name]; e != nil {
		return e.resource.Clone()
	}
	if e := store.warming[name]; e != nil {
		return e.resource.Clone()
	}
	return nil
}
