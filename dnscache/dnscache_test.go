package dnscache

import (
	"context"
	"strconv"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-8a502055a8/dnsmsg"
)

// fakeClock gives tests deterministic control over cache expiry.
type fakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func (f *fakeClock) now() time.Time {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.t
}

func (f *fakeClock) advance(d time.Duration) {
	f.mu.Lock()
	f.t = f.t.Add(d)
	f.mu.Unlock()
}

func newTestCache(t *testing.T) (*Cache, *fakeClock) {
	t.Helper()
	clk := &fakeClock{t: time.Unix(1_700_000_000, 0)}
	c := New(Config{Now: clk.now, FallbackNegativeTTL: 30 * time.Second})
	return c, clk
}

func soaRecord(zone string, ttl, minimum uint32) dnsmsg.Record {
	return dnsmsg.Record{
		Name: zone, Type: dnsmsg.TypeSOA, Class: dnsmsg.ClassIN, TTL: ttl,
		Data: &dnsmsg.SOA{
			NS: "ns." + zone, Mbox: "admin." + zone,
			Serial: 1, Refresh: 3600, Retry: 600, Expire: 86400, Minimum: minimum,
		},
	}
}

func aRecord(name string, ttl uint32, ip [4]byte) dnsmsg.Record {
	return dnsmsg.Record{
		Name: name, Type: dnsmsg.TypeA, Class: dnsmsg.ClassIN, TTL: ttl,
		Data: &dnsmsg.A{IP: ip},
	}
}

func cnameRecord(name, target string, ttl uint32) dnsmsg.Record {
	return dnsmsg.Record{
		Name: name, Type: dnsmsg.TypeCNAME, Class: dnsmsg.ClassIN, TTL: ttl,
		Data: &dnsmsg.CNAME{Target: target},
	}
}

func itoa(i int) string { return strconv.Itoa(i) }

func TestPositiveCacheAndCasePreservation(t *testing.T) {
	c, clk := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			aRecord("WWW.Example.COM", 100, [4]byte{192, 0, 2, 1}),
		},
	}
	rep := c.StoreResponse("WWW.Example.COM", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.StoredPositive != 1 {
		t.Fatalf("stored=%d", rep.StoredPositive)
	}

	// Lookup using different casing must hit the same key.
	res, ok := c.Lookup("www.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok || len(res.Records) != 1 {
		t.Fatalf("lookup hit=%v records=%d", ok, len(res.Records))
	}
	// Original casing of the owner name is preserved.
	if res.Records[0].Name != "WWW.Example.COM" {
		t.Fatalf("casing lost: %q", res.Records[0].Name)
	}
	if res.Records[0].TTL != 100 {
		t.Fatalf("ttl=%d", res.Records[0].TTL)
	}

	clk.advance(40 * time.Second)
	res, ok = c.Lookup("www.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok || res.Records[0].TTL != 60 {
		t.Fatalf("remaining ttl wrong: ok=%v ttl=%d", ok, res.Records[0].TTL)
	}

	clk.advance(61 * time.Second)
	if _, ok := c.Lookup("www.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("record should have expired")
	}
}

func TestNXDomainNegativeTTL(t *testing.T) {
	c, clk := newTestCache(t)
	// SOA TTL 3600 but MINIMUM 300: RFC 2308 mandates min(3600, 300) = 300.
	msg := &dnsmsg.Message{
		Header:    dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeNXDomain},
		Authority: []dnsmsg.Record{soaRecord("example.com", 3600, 300)},
	}
	rep := c.StoreResponse("missing.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.StoredNegative != 1 || rep.NegativeTTL != 300*time.Second {
		t.Fatalf("negative ttl=%v stored=%d", rep.NegativeTTL, rep.StoredNegative)
	}

	res, ok := c.Lookup("missing.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok || res.Negative != NXDomain {
		t.Fatalf("want NXDOMAIN hit, ok=%v kind=%d", ok, res.Negative)
	}

	// NXDOMAIN applies to every qtype at the name.
	if res, ok := c.Lookup("missing.example.com", dnsmsg.TypeAAAA, dnsmsg.ClassIN); !ok || res.Negative != NXDomain {
		t.Fatalf("NXDOMAIN must cover all types: ok=%v kind=%d", ok, res.Negative)
	}

	clk.advance(299 * time.Second)
	if res, ok := c.Lookup("missing.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); !ok || res.TTL != 1 {
		t.Fatalf("near-expiry ttl wrong: ok=%v ttl=%d", ok, res.TTL)
	}
	clk.advance(2 * time.Second)
	if _, ok := c.Lookup("missing.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("negative entry must expire at min(SOA) ttl")
	}
}

func TestNegativeTTLUsesSOATTLWhenSmaller(t *testing.T) {
	c, _ := newTestCache(t)
	// SOA TTL 60, MINIMUM 3600: min(60, 3600) = 60.
	msg := &dnsmsg.Message{
		Header:    dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeNXDomain},
		Authority: []dnsmsg.Record{soaRecord("example.com", 60, 3600)},
	}
	rep := c.StoreResponse("x.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.NegativeTTL != 60*time.Second {
		t.Fatalf("want 60s, got %v", rep.NegativeTTL)
	}
}

func TestNODATANegativeTTL(t *testing.T) {
	c, clk := newTestCache(t)
	msg := &dnsmsg.Message{
		Header:    dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Authority: []dnsmsg.Record{soaRecord("example.com", 1000, 120)},
	}
	rep := c.StoreResponse("host.example.com", dnsmsg.TypeAAAA, dnsmsg.ClassIN, msg)
	if rep.StoredNegative != 1 || rep.NegativeTTL != 120*time.Second {
		t.Fatalf("nodata ttl=%v", rep.NegativeTTL)
	}

	res, ok := c.Lookup("host.example.com", dnsmsg.TypeAAAA, dnsmsg.ClassIN)
	if !ok || res.Negative != NoData {
		t.Fatalf("want NODATA, ok=%v kind=%d", ok, res.Negative)
	}
	// NODATA is type-specific: an A query must not see the AAAA negative.
	if _, ok := c.Lookup("host.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("NODATA must not apply to other qtypes")
	}

	clk.advance(121 * time.Second)
	if _, ok := c.Lookup("host.example.com", dnsmsg.TypeAAAA, dnsmsg.ClassIN); ok {
		t.Fatal("NODATA entry must expire")
	}
}

func TestNegativeFallbackWithoutSOA(t *testing.T) {
	c, clk := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeNXDomain},
	}
	rep := c.StoreResponse("nosea.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.NegativeTTL != 30*time.Second {
		t.Fatalf("want fallback 30s, got %v", rep.NegativeTTL)
	}
	if _, ok := c.Lookup("nosea.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); !ok {
		t.Fatal("fallback negative entry should be cached")
	}
	clk.advance(31 * time.Second)
	if _, ok := c.Lookup("nosea.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("fallback negative entry must expire")
	}
}

func TestCNAMEChainAndMinTTL(t *testing.T) {
	c, clk := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			cnameRecord("a.example.com", "b.example.com", 30),
			cnameRecord("b.example.com", "c.example.com", 20),
			aRecord("c.example.com", 100, [4]byte{10, 0, 0, 1}),
		},
	}
	c.StoreResponse("a.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)

	res, ok := c.Lookup("a.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok {
		t.Fatal("expected chain hit")
	}
	if len(res.CNAME) != 2 {
		t.Fatalf("cname hops=%d", len(res.CNAME))
	}
	if len(res.Records) != 1 || res.Records[0].Name != "c.example.com" {
		t.Fatalf("terminal record wrong: %+v", res.Records)
	}
	// Minimum TTL across all hops: min(30, 20, 100) = 20.
	if res.TTL != 20 {
		t.Fatalf("merged ttl=%d want 20", res.TTL)
	}

	// Each hop is independently cached and reachable from a fresh query.
	res2, ok := c.Lookup("b.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok || len(res2.CNAME) != 1 || res2.TTL != 20 {
		t.Fatalf("shared middle CNAME lookup failed: %+v", res2)
	}

	// After the shortest hop expires, the chain can no longer complete.
	clk.advance(21 * time.Second)
	if _, ok := c.Lookup("a.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("chain must miss once a hop expires")
	}
}

func TestCNAMELoopDetection(t *testing.T) {
	c, _ := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			cnameRecord("loop1.example.com", "loop2.example.com", 60),
			cnameRecord("loop2.example.com", "loop1.example.com", 60),
		},
	}
	c.StoreResponse("loop1.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)

	res, ok := c.Lookup("loop1.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if ok {
		t.Fatal("looping chain must not be a cache hit")
	}
	if !res.Loop || len(res.CNAME) == 0 {
		t.Fatalf("expected loop flag with partial chain: %+v", res)
	}
}

func TestMaxCNAMEHops(t *testing.T) {
	c, _ := newTestCache(t)
	var answers []dnsmsg.Record
	for i := 0; i < maxCNAMEHops+3; i++ {
		answers = append(answers, cnameRecord(
			"h"+itoa(i)+".example.com", "h"+itoa(i+1)+".example.com", 60))
	}
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: answers,
	}
	c.StoreResponse("h0.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	res, ok := c.Lookup("h0.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if ok || !res.Loop {
		t.Fatalf("over-long chain must be flagged as loop/miss: ok=%v loop=%v", ok, res.Loop)
	}
}

func TestOutOfBailiwickGlueRejected(t *testing.T) {
	c, _ := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			aRecord("www.example.com", 100, [4]byte{1, 2, 3, 4}),
		},
		Authority: []dnsmsg.Record{soaRecord("example.com", 3600, 300)},
		Additional: []dnsmsg.Record{
			// In-bailiwick glue: inside the example.com zone.
			aRecord("ns1.example.com", 3600, [4]byte{5, 6, 7, 8}),
			// Out-of-bailiwick injection attempts.
			aRecord("evil.attacker.net", 3600, [4]byte{66, 66, 66, 66}),
			cnameRecord("inject.attacker.net", "www.example.com", 3600),
		},
	}
	rep := c.StoreResponse("www.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.RejectedGlue != 2 {
		t.Fatalf("rejected glue=%d want 2", rep.RejectedGlue)
	}

	// In-bailiwick glue is cached and queryable.
	if res, ok := c.Lookup("ns1.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); !ok || len(res.Records) != 1 {
		t.Fatalf("in-bailiwick glue should be cached: ok=%v", ok)
	}
	// Poison records must never be cached.
	if _, ok := c.Lookup("evil.attacker.net", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("out-of-bailiwick A record was cached")
	}
	if _, ok := c.Lookup("inject.attacker.net", dnsmsg.TypeCNAME, dnsmsg.ClassIN); ok {
		t.Fatal("out-of-bailiwick CNAME was cached")
	}
}

func TestAuthorityBailiwickEnforced(t *testing.T) {
	c, _ := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			aRecord("host.example.com", 100, [4]byte{9, 9, 9, 9}),
		},
		Authority: []dnsmsg.Record{
			soaRecord("example.com", 3600, 300),
			// NS for an unrelated zone must be rejected.
			{Name: "attacker.net", Type: dnsmsg.TypeNS, Class: dnsmsg.ClassIN, TTL: 3600,
				Data: &dnsmsg.NS{Target: "ns.attacker.net"}},
		},
	}
	rep := c.StoreResponse("host.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	if rep.RejectedAuthority != 1 {
		t.Fatalf("rejected authority=%d want 1", rep.RejectedAuthority)
	}
	if _, ok := c.Lookup("attacker.net", dnsmsg.TypeNS, dnsmsg.ClassIN); ok {
		t.Fatal("out-of-bailiwick authority record was cached")
	}
}

func TestSingleflightCoalescesMisses(t *testing.T) {
	c, _ := newTestCache(t)
	var loads int32
	release := make(chan struct{})

	loader := func(_ context.Context, key Key) (*dnsmsg.Message, error) {
		atomic.AddInt32(&loads, 1)
		<-release // block until the test releases every waiter.
		return &dnsmsg.Message{
			Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
			Answer: []dnsmsg.Record{
				aRecord(key.Name, 50, [4]byte{172, 16, 0, 1}),
			},
		}, nil
	}

	const waiters = 25
	var wg sync.WaitGroup
	results := make([]Result, waiters)
	wg.Add(waiters)
	for i := 0; i < waiters; i++ {
		go func(idx int) {
			defer wg.Done()
			res, err := c.Get(context.Background(), "sf.example.com",
				dnsmsg.TypeA, dnsmsg.ClassIN, loader)
			if err != nil {
				t.Errorf("get %d: %v", idx, err)
				return
			}
			results[idx] = res
		}(i)
	}

	// Give goroutines time to park on the singleflight call.
	time.Sleep(100 * time.Millisecond)
	if got := atomic.LoadInt32(&loads); got != 1 {
		t.Fatalf("want exactly 1 loader invocation, got %d", got)
	}
	close(release)
	wg.Wait()

	if got := atomic.LoadInt32(&loads); got != 1 {
		t.Fatalf("loader ran %d times; singleflight failed", got)
	}
	for i, res := range results {
		if !res.Hit || len(res.Records) != 1 {
			t.Fatalf("waiter %d got unusable result: %+v", i, res)
		}
	}

	// A subsequent Get must be served from the cache with no new load.
	res, err := c.Get(context.Background(), "sf.example.com",
		dnsmsg.TypeA, dnsmsg.ClassIN, loader)
	if err != nil || !res.Hit {
		t.Fatalf("post-fill get failed: %v hit=%v", err, res.Hit)
	}
	if got := atomic.LoadInt32(&loads); got != 1 {
		t.Fatalf("cached get triggered another load: %d", got)
	}
}

func TestSingleflightGroupDirectly(t *testing.T) {
	g := NewGroup()
	var calls int32
	var wg sync.WaitGroup
	for i := 0; i < 10; i++ {
		wg.Add(1)
		go func() {
			defer wg.Done()
			v, err := g.Do("k", func() (any, error) {
				atomic.AddInt32(&calls, 1)
				time.Sleep(20 * time.Millisecond)
				return "value", nil
			})
			if err != nil || v != "value" {
				t.Errorf("bad result %v %v", v, err)
			}
		}()
	}
	wg.Wait()
	if atomic.LoadInt32(&calls) != 1 {
		t.Fatalf("expected 1 call, got %d", calls)
	}
	// After completion the key is removable and a new call runs.
	v, err := g.Do("k", func() (any, error) {
		atomic.AddInt32(&calls, 1)
		return "second", nil
	})
	if err != nil || v != "second" {
		t.Fatalf("second call failed: %v %v", v, err)
	}
	if atomic.LoadInt32(&calls) != 2 {
		t.Fatalf("expected 2 calls, got %d", calls)
	}
}

func TestMaxEntriesEviction(t *testing.T) {
	clk := &fakeClock{t: time.Unix(1_700_000_000, 0)}
	c := New(Config{Now: clk.now, MaxEntries: 2})

	for i, name := range []string{"a.example.com", "b.example.com", "c.example.com"} {
		msg := &dnsmsg.Message{
			Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
			Answer: []dnsmsg.Record{
				aRecord(name, uint32(10+i*10), [4]byte{10, 0, 0, byte(i + 1)}),
			},
		}
		c.StoreResponse(name, dnsmsg.TypeA, dnsmsg.ClassIN, msg)
	}

	c.mu.Lock()
	got := len(c.rr)
	c.mu.Unlock()
	if got != 2 {
		t.Fatalf("after overflow want 2 keys, got %d", got)
	}
	// The earliest-expiring record (a, ttl 10) must have been evicted.
	if _, ok := c.Lookup("a.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); ok {
		t.Fatal("earliest-expiring key should be evicted")
	}
	if _, ok := c.Lookup("c.example.com", dnsmsg.TypeA, dnsmsg.ClassIN); !ok {
		t.Fatal("newest key should remain cached")
	}
}

func TestDuplicateRecordRefreshesTTL(t *testing.T) {
	c, clk := newTestCache(t)
	ip := [4]byte{1, 1, 1, 1}
	first := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{aRecord("dup.example.com", 10, ip)},
	}
	rep := c.StoreResponse("dup.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, first)
	if rep.StoredPositive != 1 {
		t.Fatalf("first store=%d", rep.StoredPositive)
	}

	clk.advance(5 * time.Second)
	// Re-store identical rdata: it must refresh TTL, not append a duplicate.
	second := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{aRecord("dup.example.com", 100, ip)},
	}
	rep = c.StoreResponse("dup.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, second)
	if rep.StoredPositive != 0 {
		t.Fatalf("refreshed record should not count as new: %d", rep.StoredPositive)
	}
	res, ok := c.Lookup("dup.example.com", dnsmsg.TypeA, dnsmsg.ClassIN)
	if !ok || len(res.Records) != 1 || res.Records[0].TTL != 100 {
		t.Fatalf("refresh failed: ok=%v res=%+v", ok, res)
	}
}

func TestGetReturnsLoopError(t *testing.T) {
	c, _ := newTestCache(t)
	msg := &dnsmsg.Message{
		Header: dnsmsg.Header{Response: true, RCode: dnsmsg.RCodeOK},
		Answer: []dnsmsg.Record{
			cnameRecord("x.example.com", "y.example.com", 60),
			cnameRecord("y.example.com", "x.example.com", 60),
		},
	}
	c.StoreResponse("x.example.com", dnsmsg.TypeA, dnsmsg.ClassIN, msg)

	var loaded int32
	_, err := c.Get(context.Background(), "x.example.com", dnsmsg.TypeA,
		dnsmsg.ClassIN, func(context.Context, Key) (*dnsmsg.Message, error) {
			atomic.AddInt32(&loaded, 1)
			return msg, nil
		})
	if err != ErrCNAMELoop {
		t.Fatalf("want ErrCNAMELoop, got %v", err)
	}
	if atomic.LoadInt32(&loaded) != 0 {
		t.Fatal("loop must be detected from cache without invoking loader")
	}
}
