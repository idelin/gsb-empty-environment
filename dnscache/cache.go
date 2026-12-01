// Package dnscache implements an RFC 1035 / RFC 2308 recursive-resolver
// cache. It stores positive answer sets and SOA-driven negative answers,
// walks CNAME chains with loop detection, applies RFC 2181 trust ranking via
// bailiwick checks, and deduplicates concurrent misses with singleflight.
//
// The package only depends on the standard library and the sibling dnsmsg
// package.
package dnscache

import (
	"sync"
	"time"

	"prescreen.local/ps-8a502055a8/dnsmsg"
)

const (
	// defaultNegativeTTL is used when a negative response carries no SOA.
	defaultNegativeTTL = 30 * time.Second
	// maxCNAMEHops bounds CNAME chain traversal (RFC 1034 recommends small
	// limits; resolvers commonly use 8-16).
	maxCNAMEHops = 16
)

// Key identifies a cached answer set per RFC 1035 section 3.4.2.
type Key struct {
	Name  string
	Type  dnsmsg.Type
	Class dnsmsg.Class
}

// rrEntry is one cached resource record with an absolute expiry.
type rrEntry struct {
	record   dnsmsg.Record
	expireAt time.Time
}

// negKind distinguishes the two RFC 2308 negative answers.
type negKind uint8

const (
	negNXDomain negKind = iota // RFC 2308 section 5: name does not exist.
	negNODATA                  // RFC 2308 section 3: name exists, type absent.
)

// negEntry is a cached negative answer. Its TTL is, per RFC 2308,
// min(SOA.MINIMUM field, SOA record TTL).
type negEntry struct {
	kind     negKind
	soa      *dnsmsg.SOA
	soaName  string
	expireAt time.Time
}

// Config customizes a Cache. The zero value is usable.
type Config struct {
	// MaxEntries bounds the number of stored positive keys. Zero means
	// unlimited.
	MaxEntries int
	// FallbackNegativeTTL applies when a negative response lacks an SOA.
	FallbackNegativeTTL time.Duration
	// Now supplies the clock; tests inject a fake one. Defaults to
	// time.Now.
	Now func() time.Time
}

// Report summarizes what StoreResponse accepted or rejected. Rejected
// counters expose the RFC 2181 bailiwick enforcement.
type Report struct {
	StoredPositive    int
	StoredNegative    int
	RejectedGlue      int
	RejectedAuthority int
	NegativeTTL       time.Duration
}

// Cache is a concurrency-safe DNS record cache.
type Cache struct {
	now   func() time.Time
	cfg   Config
	mu    sync.Mutex
	rr    map[Key][]rrEntry
	neg   map[Key]*negEntry
	nx    map[Key]*negEntry // name-level NXDOMAIN, keyed with Type 0
	group *Group
}

// New creates a Cache with the given configuration.
func New(cfg Config) *Cache {
	if cfg.FallbackNegativeTTL <= 0 {
		cfg.FallbackNegativeTTL = defaultNegativeTTL
	}
	now := cfg.Now
	if now == nil {
		now = time.Now
	}
	return &Cache{
		now:   now,
		cfg:   cfg,
		rr:    make(map[Key][]rrEntry),
		neg:   make(map[Key]*negEntry),
		nx:    make(map[Key]*negEntry),
		group: NewGroup(),
	}
}

func asciiLower(s string) string {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 'A' && c <= 'Z' {
			b := make([]byte, len(s))
			copy(b, s[:i])
			for j := i; j < len(s); j++ {
				c := s[j]
				if c >= 'A' && c <= 'Z' {
					c += 'a' - 'A'
				}
				b[j] = c
			}
			return string(b)
		}
	}
	return s
}

// equalName reports case-insensitive name equality (RFC 4343).
func equalName(a, b string) bool { return asciiLower(a) == asciiLower(b) }

// isSubdomain reports whether name lies within zone. The root zone
// contains everything.
func isSubdomain(zone, name string) bool {
	zone = asciiLower(zone)
	name = asciiLower(name)
	if zone == "." || zone == "" {
		return true
	}
	if name == zone {
		return true
	}
	if len(name) > len(zone)+1 && name[len(name)-len(zone)-1] == '.' &&
		name[len(name)-len(zone):] == zone {
		return true
	}
	return false
}

// zoneOf returns the parent zone that serves bailiwick for a response to
// qname: the nearest enclosing SOA in the authority section, falling back to
// the queried name itself when no SOA is present.
func (c *Cache) zoneOf(qname string, authority []dnsmsg.Record) string {
	best := ""
	for _, rec := range authority {
		soa, ok := rec.Data.(*dnsmsg.SOA)
		if !ok {
			continue
		}
		if !isSubdomain(rec.Name, qname) {
			continue
		}
		if best == "" || len(asciiLower(rec.Name)) > len(asciiLower(best)) {
			best = rec.Name
			_ = soa
		}
	}
	if best == "" {
		return qname
	}
	return best
}

// negativeTTL implements RFC 2308: TTL = min(SOA record TTL, SOA.MINIMUM).
// When no usable SOA exists the configured fallback TTL applies.
func (c *Cache) negativeTTL(authority []dnsmsg.Record) (time.Duration, *dnsmsg.SOA, string) {
	for _, rec := range authority {
		soa, ok := rec.Data.(*dnsmsg.SOA)
		if !ok {
			continue
		}
		ttl := rec.TTL
		if soa.Minimum < ttl {
			ttl = soa.Minimum
		}
		return time.Duration(ttl) * time.Second, soa, rec.Name
	}
	return c.cfg.FallbackNegativeTTL, nil, ""
}

// StoreResponse caches the contents of a response message. qname/qtype/qclass
// describe the query that produced it and anchor the trust ranking.
//
// Answer-section records are accepted along the CNAME chain rooted at qname.
// Authority records must lie within the response's SOA zone. Additional
// ("glue") records are accepted only when in-bailiwick of that zone, which
// discards out-of-bailiwick data used in classic cache-poisoning attacks.
func (c *Cache) StoreResponse(qname string, qtype dnsmsg.Type, qclass dnsmsg.Class, msg *dnsmsg.Message) Report {
	report := Report{}
	now := c.now()

	zone := c.zoneOf(qname, msg.Authority)

	c.mu.Lock()
	defer c.mu.Unlock()

	// Negative answers.
	if msg.Response && msg.RCode == dnsmsg.RCodeNXDomain {
		ttl, soa, soaName := c.negativeTTL(msg.Authority)
		entry := &negEntry{kind: negNXDomain, soa: soa, soaName: soaName, expireAt: now.Add(ttl)}
		c.nx[Key{Name: asciiLower(qname), Type: 0, Class: qclass}] = entry
		report.StoredNegative++
		report.NegativeTTL = ttl
	} else if msg.Response && msg.RCode == dnsmsg.RCodeOK && len(msg.Answer) == 0 && hasSOA(msg.Authority) {
		// NODATA: NOERROR with no answer and an SOA in authority.
		ttl, soa, soaName := c.negativeTTL(msg.Authority)
		entry := &negEntry{kind: negNODATA, soa: soa, soaName: soaName, expireAt: now.Add(ttl)}
		c.neg[Key{Name: asciiLower(qname), Type: qtype, Class: qclass}] = entry
		report.StoredNegative++
		report.NegativeTTL = ttl
	}

	// Build the accepted CNAME chain so only reachable answer data is cached.
	chain := c.answerChain(qname, qclass, msg.Answer)
	for _, rec := range msg.Answer {
		if _, ok := chain[asciiLower(rec.Name)]; !ok {
			continue
		}
		if rec.Class != qclass {
			continue
		}
		if c.putRR(rec, now) {
			report.StoredPositive++
		}
	}

	// Authority: only records inside the zone that claims the response.
	for _, rec := range msg.Authority {
		if rec.Class != qclass || !isSubdomain(zone, rec.Name) {
			report.RejectedAuthority++
			continue
		}
		if c.putRR(rec, now) {
			report.StoredPositive++
		}
	}

	// Additional/glue: accept only in-bailiwick addresses and other data.
	for _, rec := range msg.Additional {
		if rec.Class != qclass || !isSubdomain(zone, rec.Name) {
			report.RejectedGlue++
			continue
		}
		if c.putRR(rec, now) {
			report.StoredPositive++
		}
	}

	c.evictLocked()
	return report
}

// answerChain walks CNAME records within the answer section starting at
// qname and returns the set of accepted owner names (lower-cased). A loop
// terminates the walk so records beyond the cycle are not trusted.
func (c *Cache) answerChain(qname string, qclass dnsmsg.Class, answer []dnsmsg.Record) map[string]struct{} {
	accepted := make(map[string]struct{})
	current := asciiLower(qname)
	seen := make(map[string]struct{})
	for hops := 0; hops < maxCNAMEHops; hops++ {
		if _, dup := seen[current]; dup {
			return accepted
		}
		seen[current] = struct{}{}
		accepted[current] = struct{}{}

		next := ""
		for _, rec := range answer {
			if rec.Class != qclass {
				continue
			}
			cn, ok := rec.Data.(*dnsmsg.CNAME)
			if !ok || !equalName(rec.Name, current) {
				continue
			}
			next = asciiLower(cn.Target)
			break
		}
		if next == "" {
			return accepted
		}
		current = next
	}
	return accepted
}

func hasSOA(authority []dnsmsg.Record) bool {
	for _, rec := range authority {
		if _, ok := rec.Data.(*dnsmsg.SOA); ok {
			return true
		}
	}
	return false
}

// putRR stores one record, refreshing duplicates. It reports whether the
// store count should increase (new distinct records only).
func (c *Cache) putRR(rec dnsmsg.Record, now time.Time) bool {
	key := Key{Name: asciiLower(rec.Name), Type: rec.Type, Class: rec.Class}
	entry := rrEntry{record: rec, expireAt: now.Add(time.Duration(rec.TTL) * time.Second)}

	existing := c.rr[key]
	for i := range existing {
		if rdataEqual(existing[i].record.Data, rec.Data) {
			existing[i] = entry
			c.rr[key] = existing
			return false
		}
	}
	c.rr[key] = append(existing, entry)
	return true
}

// evictLocked drops expired entries and, when MaxEntries is set, trims the
// oldest remaining entries down to the limit.
func (c *Cache) evictLocked() {
	if c.cfg.MaxEntries <= 0 {
		return
	}
	now := c.now()
	for key, entries := range c.rr {
		live := entries[:0]
		for _, e := range entries {
			if e.expireAt.After(now) {
				live = append(live, e)
			}
		}
		if len(live) == 0 {
			delete(c.rr, key)
		} else {
			c.rr[key] = live
		}
	}
	for key, e := range c.neg {
		if !e.expireAt.After(now) {
			delete(c.neg, key)
		}
	}
	for key, e := range c.nx {
		if !e.expireAt.After(now) {
			delete(c.nx, key)
		}
	}

	if c.cfg.MaxEntries > 0 && len(c.rr) > c.cfg.MaxEntries {
		// Deterministic overflow policy: drop the key whose freshest record
		// expires earliest.
		for len(c.rr) > c.cfg.MaxEntries {
			var victim Key
			var victimExp time.Time
			first := true
			for key, entries := range c.rr {
				latest := entries[0].expireAt
				for _, e := range entries[1:] {
					if e.expireAt.After(latest) {
						latest = e.expireAt
					}
				}
				if first || latest.Before(victimExp) {
					victim, victimExp, first = key, latest, false
				}
			}
			delete(c.rr, victim)
		}
	}
}
