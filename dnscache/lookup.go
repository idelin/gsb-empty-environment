package dnscache

import (
	"bytes"
	"context"
	"errors"
	"time"

	"prescreen.local/ps-8a502055a8/dnsmsg"
)

// Errors returned by lookups.
var (
	// ErrCNAMELoop is returned when cached CNAME records form a cycle.
	ErrCNAMELoop = errors.New("dnscache: CNAME loop detected")
)

// NegativeKind classifies a negative cache hit.
type NegativeKind uint8

// Negative cache hit kinds.
const (
	NotNegative NegativeKind = iota
	NXDomain
	NoData
)

// Result is the outcome of a cache lookup. Exactly one of Records (possibly
// empty for a chain that ends without terminal data) or Negative is set;
// CNAME holds the chain traversed in traversal order.
type Result struct {
	// Records holds the terminal answer-set records with refreshed TTLs.
	Records []dnsmsg.Record
	// CNAME holds every CNAME record traversed, in order.
	CNAME []dnsmsg.Record
	// Negative is non-zero when a negative entry answered the query.
	Negative NegativeKind
	// TTL is the remaining lifetime in seconds: the minimum across every
	// traversed hop, including negative entries.
	TTL uint32
	// Hit reports whether the cache answered without a miss.
	Hit bool
	// Loop is set when cached CNAME records form a cycle or exceed the hop
	// limit. CNAME still contains the partial chain.
	Loop bool
}

// Lookup walks the cache for (name, qtype, qclass), following CNAME chains.
// Remaining TTLs are computed against the cache clock and the result TTL is
// the minimum across all hops as required for shared cache entries.
func (c *Cache) Lookup(name string, qtype dnsmsg.Type, qclass dnsmsg.Class) (Result, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()

	now := c.now()
	current := asciiLower(name)
	seen := make(map[string]struct{})
	result := Result{Hit: true}
	minTTL := ^uint32(0)

	for hops := 0; ; hops++ {
		if hops >= maxCNAMEHops {
			result.Hit = false
			result.Loop = true
			result.TTL = minTTLof(minTTL)
			return result, false
		}
		if _, dup := seen[current]; dup {
			// Preserve the partial chain so callers can diagnose the cycle.
			result.Hit = false
			result.Loop = true
			result.TTL = minTTLof(minTTL)
			return result, false
		}
		seen[current] = struct{}{}

		// NXDOMAIN applies to every type at the name.
		if nx, ok := c.nx[Key{Name: current, Type: 0, Class: qclass}]; ok {
			if !nx.expireAt.After(now) {
				delete(c.nx, Key{Name: current, Type: 0, Class: qclass})
			} else {
				result.Negative = NXDomain
				result.TTL = minTTL32(minTTL, uint32(ttlSeconds(nx.expireAt.Sub(now))))
				return result, true
			}
		}

		// NODATA is type-specific.
		if no, ok := c.neg[Key{Name: current, Type: qtype, Class: qclass}]; ok {
			if !no.expireAt.After(now) {
				delete(c.neg, Key{Name: current, Type: qtype, Class: qclass})
			} else {
				result.Negative = NoData
				result.TTL = minTTL32(minTTL, uint32(ttlSeconds(no.expireAt.Sub(now))))
				return result, true
			}
		}

		// A CNAME at the current name takes precedence over other types.
		if cnameRecs := c.liveRR(Key{Name: current, Type: dnsmsg.TypeCNAME, Class: qclass}, now); len(cnameRecs) > 0 {
			entry := cnameRecs[0]
			rec := entry.record
			rec.TTL = uint32(ttlSeconds(entry.ttl(now)))
			result.CNAME = append(result.CNAME, rec)
			if t := rec.TTL; t < minTTL {
				minTTL = t
			}
			cn, ok := rec.Data.(*dnsmsg.CNAME)
			if !ok {
				result.Hit = false
				result.TTL = minTTLof(minTTL)
				return result, false
			}
			current = asciiLower(cn.Target)
			continue
		}

		// Terminal answer set.
		terminal := c.liveRR(Key{Name: current, Type: qtype, Class: qclass}, now)
		if len(terminal) == 0 {
			// Chain ends without terminal data: treat as miss so the
			// resolver can fetch, but keep the traversed CNAME chain.
			result.Hit = false
			if len(result.CNAME) > 0 {
				result.TTL = minTTLof(minTTL)
				return result, false
			}
			return Result{}, false
		}
		result.Records = make([]dnsmsg.Record, 0, len(terminal))
		for _, e := range terminal {
			rec := e.record
			rec.TTL = uint32(ttlSeconds(e.expireAt.Sub(now)))
			result.Records = append(result.Records, rec)
			if rec.TTL < minTTL {
				minTTL = rec.TTL
			}
		}
		result.TTL = minTTLof(minTTL)
		return result, true
	}
}

// liveRR returns non-expired entries for key, lazily removing expired ones.
func (c *Cache) liveRR(key Key, now time.Time) []rrEntry {
	entries, ok := c.rr[key]
	if !ok {
		return nil
	}
	live := entries[:0]
	for _, e := range entries {
		if e.expireAt.After(now) {
			live = append(live, e)
		}
	}
	if len(live) == 0 {
		delete(c.rr, key)
		return nil
	}
	if len(live) != len(entries) {
		c.rr[key] = live
	}
	return live
}

func (e rrEntry) ttl(now time.Time) time.Duration {
	d := e.expireAt.Sub(now)
	if d < 0 {
		return 0
	}
	return d
}

func ttlSeconds(d time.Duration) uint32 {
	if d <= 0 {
		return 0
	}
	// Round up so a record with sub-second life is not reported as 0.
	s := uint32((d + time.Second - 1) / time.Second)
	return s
}

func minTTLof(v uint32) uint32 {
	if v == ^uint32(0) {
		return 0
	}
	return v
}

func minTTL32(a, b uint32) uint32 {
	if a < b {
		return a
	}
	return b
}

// Loader fetches and stores a response on a cache miss. It is invoked at
// most once at a time for a given key thanks to singleflight.
type Loader func(ctx context.Context, key Key) (*dnsmsg.Message, error)

// Get returns a cached result or invokes load through a singleflight group.
// Concurrent requests for the same (name, type, class) share one loader
// call; the first successful response is stored and handed to every waiter.
func (c *Cache) Get(ctx context.Context, name string, qtype dnsmsg.Type, qclass dnsmsg.Class, load Loader) (Result, error) {
	key := Key{Name: asciiLower(name), Type: qtype, Class: qclass}

	if res, ok := c.Lookup(name, qtype, qclass); ok {
		return res, nil
	} else if res.Loop {
		return res, ErrCNAMELoop
	}

	v, err := c.group.DoCtx(ctx, key.String(), func() (any, error) {
		// Re-check under the group lock window: an earlier caller may have
		// populated the cache while we waited.
		if res, ok := c.Lookup(name, qtype, qclass); ok {
			return res, nil
		}
		msg, err := load(ctx, key)
		if err != nil {
			return Result{}, err
		}
		if msg != nil {
			c.StoreResponse(key.Name, qtype, qclass, msg)
		}
		res, _ := c.Lookup(name, qtype, qclass)
		if res.Loop {
			return res, ErrCNAMELoop
		}
		return res, nil
	})
	if err != nil {
		return Result{}, err
	}
	return v.(Result), nil
}

// String renders the key for use as a singleflight map key.
func (k Key) String() string {
	return k.Name + "|" + u16(uint16(k.Type)) + "|" + u16(uint16(k.Class))
}

func u16(v uint16) string {
	const hex = "0123456789abcdef"
	out := make([]byte, 4)
	for i := 3; i >= 0; i-- {
		out[i] = hex[v&0x0F]
		v >>= 4
	}
	return string(out)
}

// rdataEqual compares two rdata values by wire encoding.
func rdataEqual(a, b dnsmsg.RData) bool {
	if a == nil || b == nil {
		return a == b
	}
	ab, err := dnsmsg.PackRData(a)
	if err != nil {
		return false
	}
	bb, err := dnsmsg.PackRData(b)
	if err != nil {
		return false
	}
	return bytes.Equal(ab, bb)
}
