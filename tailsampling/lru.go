package tailsampling

import "container/list"

// lru is a fixed-capacity, thread-unsafe least-recently-used map.
//
// The Processor owns a single goroutine contract and performs its own
// synchronization, so the cache itself stays allocation-light.
type lru[K comparable, V any] struct {
	capacity int
	items    map[K]*list.Element
	order    *list.List
}

type lruEntry[K comparable, V any] struct {
	key   K
	value V
}

func newLRU[K comparable, V any](capacity int) *lru[K, V] {
	return &lru[K, V]{
		capacity: capacity,
		items:    make(map[K]*list.Element),
		order:    list.New(),
	}
}

// Len returns the number of cached entries.
func (c *lru[K, V]) Len() int {
	return len(c.items)
}

// Get returns a value and moves it to the most-recently-used position.
func (c *lru[K, V]) Get(key K) (V, bool) {
	var zero V
	element, ok := c.items[key]
	if !ok {
		return zero, false
	}
	c.order.MoveToFront(element)
	return element.Value.(*lruEntry[K, V]).value, true
}

// Peek returns a value without changing recency.
func (c *lru[K, V]) Peek(key K) (V, bool) {
	var zero V
	element, ok := c.items[key]
	if !ok {
		return zero, false
	}
	return element.Value.(*lruEntry[K, V]).value, true
}

// Put inserts or refreshes an entry, evicting the oldest entry when full.
// The evicted key/value are returned so callers can observe cache pressure.
func (c *lru[K, V]) Put(key K, value V) (evictedKey K, evictedValue V, evicted bool) {
	if element, ok := c.items[key]; ok {
		c.order.MoveToFront(element)
		element.Value.(*lruEntry[K, V]).value = value
		return evictedKey, evictedValue, false
	}

	element := c.order.PushFront(&lruEntry[K, V]{key: key, value: value})
	c.items[key] = element

	if c.capacity > 0 && c.order.Len() > c.capacity {
		oldest := c.order.Back()
		if oldest != nil {
			entry := oldest.Value.(*lruEntry[K, V])
			evictedKey = entry.key
			evictedValue = entry.value
			evicted = true
			c.removeElement(oldest)
		}
	}
	return evictedKey, evictedValue, evicted
}

// Delete removes an entry if present.
func (c *lru[K, V]) Delete(key K) bool {
	element, ok := c.items[key]
	if !ok {
		return false
	}
	c.removeElement(element)
	return true
}

// Oldest returns the least-recently-used entry without removing it.
func (c *lru[K, V]) Oldest() (K, V, bool) {
	var zeroKey K
	var zeroValue V
	oldest := c.order.Back()
	if oldest == nil {
		return zeroKey, zeroValue, false
	}
	entry := oldest.Value.(*lruEntry[K, V])
	return entry.key, entry.value, true
}

// Values returns all cached values from most to least recently used.
func (c *lru[K, V]) Values() []V {
	out := make([]V, 0, len(c.items))
	for element := c.order.Front(); element != nil; element = element.Next() {
		out = append(out, element.Value.(*lruEntry[K, V]).value)
	}
	return out
}

func (c *lru[K, V]) removeElement(element *list.Element) {
	entry := element.Value.(*lruEntry[K, V])
	delete(c.items, entry.key)
	c.order.Remove(element)
}
