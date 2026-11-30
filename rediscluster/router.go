package rediscluster

import (
	"errors"
	"sync"
	"time"
)

// MaxRedirects is the maximum number of MOVED/ASK hops a Router follows
// before giving up, matching the Redis client redirection-loop guard.
const MaxRedirects = 16

// Router is the built-in smart client. It keeps a slot-to-node cache, follows
// MOVED permanently by refreshing the cache, follows ASK one-shot with an
// ASKING prefix without touching the cache, and backs off on TRYAGAIN.
type Router struct {
	cluster *Cluster

	cacheMu   sync.Mutex
	slotOwner []string

	maxRedirects int
	maxTryAgain  int
	backoff      func(attempt int) time.Duration
	sleeper      func(d time.Duration)
}

// RouterOption customizes a Router.
type RouterOption func(*Router)

// WithMaxRedirects overrides the 16-hop redirection-loop limit.
func WithMaxRedirects(n int) RouterOption {
	return func(r *Router) { r.maxRedirects = n }
}

// WithTryAgainRetries sets how many TRYAGAIN backoffs are attempted.
func WithTryAgainRetries(n int) RouterOption {
	return func(r *Router) { r.maxTryAgain = n }
}

// WithBackoff replaces the exponential TRYAGAIN backoff schedule.
func WithBackoff(f func(attempt int) time.Duration) RouterOption {
	return func(r *Router) { r.backoff = f }
}

// WithSleeper replaces time.Sleep, mainly to keep unit tests deterministic.
func WithSleeper(f func(time.Duration)) RouterOption {
	return func(r *Router) { r.sleeper = f }
}

// NewRouter builds a smart client whose slot cache is populated immediately
// from the cluster's current slot table.
func NewRouter(cluster *Cluster, opts ...RouterOption) *Router {
	r := &Router{
		cluster:      cluster,
		slotOwner:    make([]string, SlotCount),
		maxRedirects: MaxRedirects,
		maxTryAgain:  5,
		backoff: func(attempt int) time.Duration {
			d := time.Duration(1<<uint(attempt)) * 10 * time.Millisecond
			if d > 200*time.Millisecond {
				d = 200 * time.Millisecond
			}
			return d
		},
		sleeper: time.Sleep,
	}
	for _, opt := range opts {
		opt(r)
	}
	r.RefreshSlots()
	return r
}

// RefreshSlots rebuilds the whole slot cache from the cluster control plane.
func (r *Router) RefreshSlots() {
	table := r.cluster.SlotTable()
	cache := make([]string, SlotCount)
	for slot, claim := range table {
		cache[slot] = claim.OwnerAddr
	}
	r.cacheMu.Lock()
	r.slotOwner = cache
	r.cacheMu.Unlock()
}

// cachedOwner returns the cached owner of slot.
func (r *Router) cachedOwner(slot int) string {
	r.cacheMu.Lock()
	defer r.cacheMu.Unlock()
	return r.slotOwner[slot]
}

// updateCachedOwner applies one permanent MOVED correction to the cache.
func (r *Router) updateCachedOwner(slot int, addr string) {
	r.cacheMu.Lock()
	r.slotOwner[slot] = addr
	r.cacheMu.Unlock()
}

// Do executes op with full cluster redirection semantics.
func (r *Router) Do(op Op) (*OpResult, error) {
	keys, err := op.keys()
	if err != nil {
		return nil, err
	}
	slot, err := checkSameSlot(keys)
	if err != nil {
		// Client-side CROSSSLOT interception: no node is ever contacted.
		return nil, err
	}

	var (
		askTarget string
		tryAgains int
		hops      int
	)

	for {
		addr := askTarget
		asking := addr != ""
		if addr == "" {
			addr = r.cachedOwner(slot)
			if addr == "" {
				// Unknown slot: rebuild the whole cache once before failing.
				r.RefreshSlots()
				addr = r.cachedOwner(slot)
				if addr == "" {
					return nil, ErrClusterDown
				}
			}
		}

		node, ok := r.cluster.NodeByAddr(addr)
		if !ok {
			return nil, ErrUnknownNode
		}

		session := node.NewSession()
		if asking {
			session.Asking()
		}
		result, execErr := node.Execute(session, op)
		if execErr == nil {
			return result, nil
		}

		var redirect *RedirectError
		switch {
		case errors.Is(execErr, ErrTryAgain):
			if tryAgains >= r.maxTryAgain {
				return nil, ErrTryAgainExhausted
			}
			tryAgains++
			r.sleeper(r.backoff(tryAgains))
			// TRYAGAIN never changes routing: retry the same target.
			continue
		case errors.As(execErr, &redirect):
			hops++
			if hops > r.maxRedirects {
				return nil, ErrRedirectLoop
			}
			switch redirect.Kind {
			case RedirectMoved:
				// Permanent topology change: refresh the cached owner and
				// drop any in-flight ASK target.
				r.updateCachedOwner(slot, redirect.Addr)
				askTarget = ""
			case RedirectAsk:
				// Temporary migration redirection: do NOT pollute the slot
				// cache; the next single hop carries ASKING.
				askTarget = redirect.Addr
			}
		default:
			return nil, execErr
		}
	}
}

// Get is the routed single-key GET convenience wrapper.
func (r *Router) Get(key string) (string, bool, error) {
	result, err := r.Do(NewGet(key))
	if err != nil {
		return "", false, err
	}
	return result.Value, result.Found, nil
}

// Set is the routed single-key SET convenience wrapper.
func (r *Router) Set(key, value string) error {
	_, err := r.Do(NewSet(key, value))
	return err
}

// Del is the routed single-key DEL convenience wrapper.
func (r *Router) Del(key string) (bool, error) {
	result, err := r.Do(NewDel(key))
	if err != nil {
		return false, err
	}
	return result.Found, nil
}

// MGet is the routed multi-key GET convenience wrapper.
func (r *Router) MGet(keys ...string) ([]Item, error) {
	result, err := r.Do(NewMGet(keys...))
	if err != nil {
		return nil, err
	}
	return result.Items, nil
}

// MSet is the routed multi-key SET convenience wrapper.
func (r *Router) MSet(items ...Item) error {
	_, err := r.Do(NewMSet(items...))
	return err
}

// CachedSlotOwner exposes the router cache entry for tests.
func (r *Router) CachedSlotOwner(slot int) string {
	return r.cachedOwner(slot)
}
