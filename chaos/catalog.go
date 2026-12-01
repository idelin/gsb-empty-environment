package chaos

import (
	"context"
	"fmt"
	"sync"
)

// TargetSource resolves declarative selectors to concrete targets. Production
// implementations may back this with a service-discovery or CMDB client.
type TargetSource interface {
	Resolve(ctx context.Context, selector Selector) ([]Target, error)
}

// InventorySizeProvider is implemented by catalogs that know the total
// instance population used as the blast-radius percentage denominator.
// Catalogs without it fall back to the resolved set size.
type InventorySizeProvider interface {
	InventorySize() int
}

// MemoryCatalog is a concurrency-safe in-memory TargetSource used by tests
// and lightweight deployments.
type MemoryCatalog struct {
	mu      sync.RWMutex
	targets []Target
}

// NewMemoryCatalog creates a catalog seeded with the given targets.
func NewMemoryCatalog(targets ...Target) *MemoryCatalog {
	return &MemoryCatalog{targets: append([]Target(nil), targets...)}
}

// Add appends a target to the catalog.
func (c *MemoryCatalog) Add(target Target) {
	c.mu.Lock()
	c.targets = append(c.targets, target)
	c.mu.Unlock()
}

// All returns a defensive copy of every catalog target.
func (c *MemoryCatalog) All() []Target {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return append([]Target(nil), c.targets...)
}

// InventorySize returns the total number of catalog instances.
func (c *MemoryCatalog) InventorySize() int {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return len(c.targets)
}

// Resolve implements TargetSource. Explicit IDs are returned in selector
// order and must all exist; label/service/AZ criteria then further filter
// the result. When no IDs are given the whole catalog is filtered.
func (c *MemoryCatalog) Resolve(_ context.Context, selector Selector) ([]Target, error) {
	all := c.All()
	if len(selector.IDs) > 0 {
		byID := make(map[string]Target, len(all))
		for _, target := range all {
			byID[target.ID] = target
		}
		resolved := make([]Target, 0, len(selector.IDs))
		seen := make(map[string]struct{}, len(selector.IDs))
		for _, id := range selector.IDs {
			if _, duplicate := seen[id]; duplicate {
				continue
			}
			seen[id] = struct{}{}
			target, ok := byID[id]
			if !ok {
				return nil, fmt.Errorf("%w: %q", ErrUnknownTarget, id)
			}
			resolved = append(resolved, target)
		}
		filtered := resolved[:0]
		for _, target := range resolved {
			if matchSelector(target, selector) {
				filtered = append(filtered, target)
			}
		}
		return filtered, nil
	}
	resolved := make([]Target, 0, len(all))
	for _, target := range all {
		if matchSelector(target, selector) {
			resolved = append(resolved, target)
		}
	}
	return resolved, nil
}

func matchSelector(target Target, selector Selector) bool {
	if selector.Service != "" && target.Service != selector.Service {
		return false
	}
	if len(selector.AZs) > 0 {
		matchedAZ := false
		for _, az := range selector.AZs {
			if az == target.AZ {
				matchedAZ = true
				break
			}
		}
		if !matchedAZ {
			return false
		}
	}
	for key, expected := range selector.Labels {
		value, ok := target.Labels[key]
		if !ok || value != expected {
			return false
		}
	}
	return true
}
