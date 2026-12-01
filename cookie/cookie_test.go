package cookie

import (
	"bytes"
	"encoding/hex"
	"net"
	"sync"
	"testing"
	"time"
)

type fakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func newFakeClock(t time.Time) *fakeClock { return &fakeClock{t: t} }

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *fakeClock) Set(t time.Time) {
	c.mu.Lock()
	c.t = t
	c.mu.Unlock()
}

func (c *fakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.t = c.t.Add(d)
	c.mu.Unlock()
}

func TestBlake2sReferenceVectors(t *testing.T) {
	cases := []struct {
		name string
		key  []byte
		msg  []byte
		want string
	}{
		{"empty", nil, nil, "69217a3079908094e11121d042354a7c1f55b6482ca1a51e1b250dfd1ed0eef9"},
		{"abc", nil, []byte("abc"), "508c5e8c327c14e2e1a72ba34eeb452f37458b209ed63a294d999b4c86675982"},
		{"hello", nil, []byte("hello world"), "9aec6806794561107e594b1f6a8a6b0c92a0cba9acf5e5e93cca06f781813b0b"},
		{"keyed", bytesRepeat(32), []byte("hello"), "9eb0cbcd6be5835f87e6c7d7f9bfcb07454a311777a671f274222bab4c191dea"},
	}
	for _, tc := range cases {
		got := blake2s256(tc.key, tc.msg)
		if hex.EncodeToString(got[:]) != tc.want {
			t.Fatalf("BLAKE2s-%s mismatch:\ngot  %x\nwant %s", tc.name, got, tc.want)
		}
	}

	hmacWant := "f93215bb90d4af4c3061cd932fb169fb8bb8a91d0b4022baea1271e1323cd9a0"
	got := hmacBLAKE2s([]byte("key"), []byte("The quick brown fox jumps over the lazy dog"))
	if hex.EncodeToString(got[:]) != hmacWant {
		t.Fatalf("HMAC-BLAKE2s mismatch: got %x want %s", got, hmacWant)
	}
}

func bytesRepeat(n int) []byte {
	b := make([]byte, n)
	for i := range b {
		b[i] = byte(i)
	}
	return b
}

// TestCookieDerivationMatchesReference cross-checks the full cookie chain
// (period-key HMAC + IP/period tag HMAC) against an independent Python
// hashlib/hmac derivation with the same construction.
func TestCookieDerivationMatchesReference(t *testing.T) {
	master := bytesRepeat(32)
	period := DefaultCookiePeriod
	p := int64(123456)
	clock := newFakeClock(time.Unix(0, p*int64(period)).UTC())
	auth := NewAuthority(AuthorityConfig{
		Period:    period,
		MasterKey: master,
		Now:       clock.Now,
	})
	ip := net.IPv4(203, 0, 113, 7)
	token := auth.Mint(ip)
	wantTag := "6ccc5132eab46ab307e98344147b0a6998d9333d65f17c9954a6407e4021302b"
	if got := hex.EncodeToString(token[8:]); got != wantTag {
		t.Fatalf("cookie tag mismatch:\ngot  %s\nwant %s", got, wantTag)
	}
	if !auth.Verify(token, ip) {
		t.Fatal("reference cookie must verify")
	}
}

func alignedPeriodStart(t *testing.T, clock *fakeClock, period time.Duration) time.Time {
	t.Helper()
	base := time.Unix(1700000000, 0).UTC()
	p := base.UnixNano() / int64(period)
	start := time.Unix(0, p*int64(period)).UTC()
	clock.Set(start)
	return start
}

func TestCookieRotationBoundaryStrict(t *testing.T) {
	clock := newFakeClock(time.Time{})
	period := DefaultCookiePeriod // 2 minutes
	start := alignedPeriodStart(t, clock, period)
	if got := clock.Now().Equal(start); !got {
		t.Fatal("clock not aligned to period start")
	}
	auth := NewAuthority(AuthorityConfig{Period: period, Grace: 0, Now: clock.Now})
	ip := net.ParseIP("198.51.100.23")

	c0 := auth.Mint(ip)
	if len(c0) != CookieTokenLen {
		t.Fatalf("token length %d want %d", len(c0), CookieTokenLen)
	}

	// One second before the boundary: still valid.
	clock.Set(start.Add(period - time.Second))
	if !auth.Verify(c0, ip) {
		t.Fatal("cookie should be valid 1s before rotation boundary")
	}

	// Exactly at the boundary the old period cookie expires.
	clock.Set(start.Add(period))
	if auth.Verify(c0, ip) {
		t.Fatal("old-period cookie must be rejected at the exact rotation boundary")
	}

	// A cookie minted in the new period is valid.
	c1 := auth.Mint(ip)
	if bytes.Equal(c0, c1) {
		t.Fatal("cookies across periods must differ")
	}
	if !auth.Verify(c1, ip) {
		t.Fatal("new-period cookie must verify at boundary")
	}
	clock.Advance(period - time.Second)
	if !auth.Verify(c1, ip) {
		t.Fatal("new cookie should remain valid within its period")
	}
	clock.Advance(time.Second) // now exactly one full period after boundary
	if auth.Verify(c1, ip) {
		t.Fatal("period-1 cookie must expire at next boundary")
	}
}

func TestCookieGraceOverlap(t *testing.T) {
	clock := newFakeClock(time.Time{})
	period := DefaultCookiePeriod
	start := alignedPeriodStart(t, clock, period)
	auth := NewAuthority(AuthorityConfig{Period: period, Grace: 30 * time.Second, Now: clock.Now})
	ip := net.ParseIP("198.51.100.24")
	c0 := auth.Mint(ip)

	boundary := start.Add(period)
	clock.Set(boundary.Add(10 * time.Second))
	if !auth.Verify(c0, ip) {
		t.Fatal("previous-period cookie should survive inside grace window")
	}
	clock.Set(boundary.Add(29 * time.Second))
	if !auth.Verify(c0, ip) {
		t.Fatal("cookie should be valid just before grace expiry")
	}
	clock.Set(boundary.Add(31 * time.Second))
	if auth.Verify(c0, ip) {
		t.Fatal("cookie must be rejected after grace window")
	}
}

func TestCookieBindingAndTampering(t *testing.T) {
	clock := newFakeClock(time.Unix(1700000000, 0).UTC())
	auth := NewAuthority(AuthorityConfig{Now: clock.Now})
	v4 := net.ParseIP("203.0.113.9")
	v6 := net.ParseIP("2001:db8::1")
	tok := auth.Mint(v4)

	if !auth.Verify(tok, v4) {
		t.Fatal("valid cookie rejected")
	}
	if auth.Verify(tok, net.ParseIP("203.0.113.10")) {
		t.Fatal("cookie accepted for different IPv4 source")
	}
	if auth.Verify(tok, v6) {
		t.Fatal("IPv4 cookie accepted for IPv6 source")
	}
	v6Tok := auth.Mint(v6)
	if !auth.Verify(v6Tok, v6) || auth.Verify(v6Tok, v4) {
		t.Fatal("IPv6 cookie binding wrong")
	}

	tamperedTag := append([]byte(nil), tok...)
	tamperedTag[len(tamperedTag)-1] ^= 0x01
	if auth.Verify(tamperedTag, v4) {
		t.Fatal("tampered tag accepted")
	}
	tamperedPeriod := append([]byte(nil), tok...)
	tamperedPeriod[0] ^= 0x80
	if auth.Verify(tamperedPeriod, v4) {
		t.Fatal("tampered period accepted")
	}
	for _, bad := range [][]byte{nil, []byte{}, tok[:10], tok[1:], make([]byte, CookieTokenLen)} {
		if auth.Verify(bad, v4) {
			t.Fatalf("malformed token accepted: len=%d", len(bad))
		}
	}
	if auth.Verify(tok, nil) {
		t.Fatal("nil IP must be rejected")
	}
	if err := auth.VerifyWithError(tok, v4); err != nil {
		t.Fatalf("VerifyWithError on valid token: %v", err)
	}
}

func TestCookieAuthorityConcurrentRace(t *testing.T) {
	auth := NewAuthority(AuthorityConfig{}) // real clock, default 2m period
	var wg sync.WaitGroup
	for g := 0; g < 32; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			ip := net.IPv4(10, byte(g/256), byte(g), 1)
			for i := 0; i < 50; i++ {
				tok := auth.Mint(ip)
				if !auth.Verify(tok, ip) {
					t.Errorf("concurrent cookie verify failed g=%d i=%d", g, i)
					return
				}
				bad := append([]byte(nil), tok...)
				bad[CookieTokenLen-1] ^= 0xFF
				if auth.Verify(bad, ip) {
					t.Errorf("tampered cookie accepted g=%d", g)
					return
				}
			}
		}(g)
	}
	wg.Wait()
}

func TestTokenBucketRefillAndBurst(t *testing.T) {
	clock := newFakeClock(time.Unix(1000, 0))
	l := NewIPLimiter(IPLimiterConfig{RatePerSecond: 10, Burst: 2, Now: clock.Now})
	ip := net.ParseIP("192.0.2.1")
	if !l.Allow(ip) || !l.Allow(ip) {
		t.Fatal("burst allowance should permit two replies")
	}
	if l.Allow(ip) {
		t.Fatal("third reply must be denied with empty bucket")
	}
	clock.Advance(100 * time.Millisecond) // +1 token at 10/s
	if !l.Allow(ip) {
		t.Fatal("refilled token should permit one reply")
	}
	if l.Allow(ip) {
		t.Fatal("bucket should be empty again")
	}
	clock.Advance(time.Second) // refill capped at burst=2
	if !l.Allow(ip) || !l.Allow(ip) {
		t.Fatal("full refill should restore burst")
	}
	if l.Allow(ip) {
		t.Fatal("beyond burst must deny")
	}
}

func TestIPLimiterPerIPIsolationAndPrune(t *testing.T) {
	clock := newFakeClock(time.Unix(2000, 0))
	l := NewIPLimiter(IPLimiterConfig{RatePerSecond: 1, Burst: 1, Now: clock.Now})
	a := net.ParseIP("192.0.2.2")
	b := net.ParseIP("192.0.2.3")
	if !l.Allow(a) {
		t.Fatal("IP A first allow")
	}
	if l.Allow(a) {
		t.Fatal("IP A second denied")
	}
	if !l.Allow(b) {
		t.Fatal("IP B has independent bucket")
	}
	if l.BucketCount() != 2 {
		t.Fatalf("bucket count=%d want 2", l.BucketCount())
	}
	clock.Advance(2 * time.Minute)
	if removed := l.Prune(time.Minute); removed != 2 {
		t.Fatalf("prune removed=%d want 2", removed)
	}
	if l.BucketCount() != 0 {
		t.Fatalf("bucket count after prune=%d", l.BucketCount())
	}
}

func TestLoadGateHysteresis(t *testing.T) {
	g := NewLoadGateHysteresis(100, 75)
	if g.UnderLoad() {
		t.Fatal("gate starts relaxed")
	}
	g.UpdateDepth(99)
	if g.UnderLoad() {
		t.Fatal("below high watermark must stay relaxed")
	}
	g.UpdateDepth(100)
	if !g.UnderLoad() {
		t.Fatal("depth at high watermark must enter under-load")
	}
	g.UpdateDepth(80)
	if !g.UnderLoad() {
		t.Fatal("hysteresis: 80 > low 75 must stay under load")
	}
	g.UpdateDepth(76)
	if !g.UnderLoad() {
		t.Fatal("76 > 75 must stay under load")
	}
	g.UpdateDepth(75)
	if g.UnderLoad() {
		t.Fatal("depth at exit watermark must leave under-load")
	}
	if g.Transitions() != 2 {
		t.Fatalf("transitions=%d want 2", g.Transitions())
	}

	g2 := NewLoadGate(5)
	g2.AddDepth(3)
	if g2.UnderLoad() {
		t.Fatal("AddDepth(3) below 5")
	}
	g2.AddDepth(2)
	if !g2.UnderLoad() {
		t.Fatal("AddDepth to 5 must trip")
	}
	g2.AddDepth(-100)
	if g2.Depth() != 0 || g2.UnderLoad() {
		t.Fatal("negative depth clamped to 0 and gate released")
	}
}

func TestManagerLoadAwareCookieFlow(t *testing.T) {
	clock := newFakeClock(time.Unix(1700000000, 0).UTC())
	auth := NewAuthority(AuthorityConfig{Now: clock.Now})
	gate := NewLoadGate(5)
	limiter := NewIPLimiter(IPLimiterConfig{RatePerSecond: 1000, Burst: 1000, Now: clock.Now})
	macKey := []byte("0123456789abcdef0123456789abcdef") // 32 bytes
	mgr := NewManager(ManagerConfig{
		Authority: auth, Gate: gate, Limiter: limiter, MAC1Key: macKey,
	})
	ip := net.ParseIP("203.0.113.50")
	msg := []byte("handshake-init|v1|client-ephemeral")
	mac := ComputeMAC1(macKey, msg)

	// Below watermark: valid MAC1 handshake proceeds without cookie.
	gate.UpdateDepth(2)
	res := mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac})
	if res.Decision != DecisionAccept {
		t.Fatalf("relaxed decision=%v want Accept", res.Decision)
	}

	// Bad MAC1 is dropped regardless of load.
	badMAC := append([]byte(nil), mac...)
	badMAC[0] ^= 1
	if r := mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: badMAC}); r.Decision != DecisionBadMAC1 {
		t.Fatalf("bad MAC1 decision=%v want BadMAC1", r.Decision)
	}
	if r := mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac[:16]}); r.Decision != DecisionBadMAC1 {
		t.Fatal("short MAC1 must be rejected")
	}

	// Above watermark: missing cookie triggers a Cookie Reply challenge.
	gate.UpdateDepth(6)
	res = mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac})
	if res.Decision != DecisionChallenge || len(res.Cookie) != CookieTokenLen {
		t.Fatalf("under-load no-cookie decision=%v cookieLen=%d", res.Decision, len(res.Cookie))
	}

	// Client retries with the issued cookie -> accepted.
	res = mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac, Cookie: res.Cookie})
	if res.Decision != DecisionAccept {
		t.Fatalf("valid cookie retry decision=%v want Accept", res.Decision)
	}

	// Garbage cookie -> another challenge (bucket has ample tokens).
	res = mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac, Cookie: []byte("nope")})
	if res.Decision != DecisionChallenge {
		t.Fatalf("bad cookie decision=%v want Challenge", res.Decision)
	}

	// Cookie bound to another IP is not accepted for this source.
	other := auth.Mint(net.ParseIP("203.0.113.99"))
	res = mgr.Process(Handshake{SourceIP: ip, Message: msg, MAC1: mac, Cookie: other})
	if res.Decision != DecisionChallenge {
		t.Fatalf("foreign-IP cookie decision=%v want Challenge", res.Decision)
	}
}

func TestManagerCookieReplyRateLimitedPerIP(t *testing.T) {
	clock := newFakeClock(time.Unix(1700000000, 0).UTC())
	auth := NewAuthority(AuthorityConfig{Now: clock.Now})
	gate := NewLoadGate(1)
	gate.UpdateDepth(1) // immediately under load
	limiter := NewIPLimiter(IPLimiterConfig{RatePerSecond: 1, Burst: 1, Now: clock.Now})
	macKey := bytesRepeat(16) // 16-byte key is allowed for MAC1
	mgr := NewManager(ManagerConfig{Authority: auth, Gate: gate, Limiter: limiter, MAC1Key: macKey})
	ip := net.ParseIP("198.51.100.77")
	msg := []byte("hs")
	mac := ComputeMAC1(macKey, msg)
	h := Handshake{SourceIP: ip, Message: msg, MAC1: mac}

	if r := mgr.Process(h); r.Decision != DecisionChallenge {
		t.Fatalf("first challenge decision=%v want Challenge", r.Decision)
	}
	if r := mgr.Process(h); r.Decision != DecisionRateLimited {
		t.Fatalf("immediate flood decision=%v want RateLimited", r.Decision)
	}
	// A different source IP has its own bucket and still gets a reply.
	h2 := h
	h2.SourceIP = net.ParseIP("198.51.100.78")
	if r := mgr.Process(h2); r.Decision != DecisionChallenge {
		t.Fatalf("other IP decision=%v want Challenge", r.Decision)
	}
	// After one second the first IP refills one token.
	clock.Advance(time.Second)
	if r := mgr.Process(h); r.Decision != DecisionChallenge {
		t.Fatalf("after refill decision=%v want Challenge", r.Decision)
	}
}

func TestManagerConcurrentProcessRace(t *testing.T) {
	auth := NewAuthority(AuthorityConfig{})
	gate := NewLoadGate(64)
	gate.UpdateDepth(128)
	limiter := NewIPLimiter(IPLimiterConfig{RatePerSecond: 100000, Burst: 100000})
	macKey := bytesRepeat(32)
	mgr := NewManager(ManagerConfig{Authority: auth, Gate: gate, Limiter: limiter, MAC1Key: macKey})
	msg := []byte("concurrent-handshake-message")
	mac := ComputeMAC1(macKey, msg)

	var wg sync.WaitGroup
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			ip := net.IPv4(10, 0, byte(g>>8), byte(g))
			for i := 0; i < 100; i++ {
				h := Handshake{SourceIP: ip, Message: msg, MAC1: mac}
				if i%2 == 0 {
					h.Cookie = auth.Mint(ip)
				}
				r := mgr.Process(h)
				switch r.Decision {
				case DecisionAccept, DecisionChallenge, DecisionRateLimited:
				case DecisionBadMAC1:
					t.Errorf("valid MAC1 rejected under concurrency g=%d", g)
				}
				if r.Decision == DecisionChallenge && len(r.Cookie) != CookieTokenLen {
					t.Errorf("challenge cookie length %d", len(r.Cookie))
				}
			}
		}(g)
	}
	wg.Wait()
}

func TestDefaultPeriodIsTwoMinutes(t *testing.T) {
	if DefaultCookiePeriod != 2*time.Minute {
		t.Fatalf("default period=%v want 2m", DefaultCookiePeriod)
	}
	a := NewAuthority(AuthorityConfig{})
	if a.Period() != 2*time.Minute {
		t.Fatalf("authority period=%v", a.Period())
	}
}
