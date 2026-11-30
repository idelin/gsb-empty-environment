package xdsclient

import "fmt"

// ActiveResource returns a clone of the active resource, or nil if the name
// is absent or still warming.
func (m *Manager) ActiveResource(t ResourceType, name string) (*Resource, error) {
	if !validType(t) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.activeResourceLocked(t, name), nil
}

// WarmingResource returns a clone of the resource parked in the warming slot,
// or nil if there is none.
func (m *Manager) WarmingResource(t ResourceType, name string) (*Resource, error) {
	if !validType(t) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	if e := m.stores[t].warming[name]; e != nil {
		return e.resource.Clone(), nil
	}
	return nil, nil
}

// ResourceState reports whether name is Active, Warming or Absent. When both
// slots exist (an old active version plus a warming replacement) the newer
// warming slot is reported, matching the state of the pending update.
func (m *Manager) ResourceState(t ResourceType, name string) (LifecycleState, error) {
	if !validType(t) {
		return StateAbsent, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	store := m.stores[t]
	if _, ok := store.warming[name]; ok {
		return StateWarming, nil
	}
	if _, ok := store.active[name]; ok {
		return StateActive, nil
	}
	return StateAbsent, nil
}

// ActiveResources returns clones of every active resource of one type, keyed
// by resource name.
func (m *Manager) ActiveResources(t ResourceType) (map[string]*Resource, error) {
	if !validType(t) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	out := make(map[string]*Resource, len(m.stores[t].active))
	for name, e := range m.stores[t].active {
		out[name] = e.resource.Clone()
	}
	return out, nil
}

// InitialResourceVersions returns the per-resource version map used by a
// reconnected Delta stream (active and warming resources).
func (m *Manager) InitialResourceVersions(t ResourceType) (map[string]string, error) {
	if !validType(t) {
		return nil, fmt.Errorf("xdsclient: unknown resource type %q", t)
	}
	m.mu.RLock()
	defer m.mu.RUnlock()
	return m.heldVersionsLocked(t), nil
}
