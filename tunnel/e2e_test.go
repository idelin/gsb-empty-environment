package tunnel_test

import (
	"crypto/aes"
	"crypto/cipher"
	"encoding/binary"
	"net"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-f8aabe44e1/cookie"
	"prescreen.local/ps-f8aabe44e1/replay"
	"prescreen.local/ps-f8aabe44e1/session"
)

type e2eClock struct {
	mu sync.Mutex
	t  time.Time
}

func (c *e2eClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.t
}

func (c *e2eClock) Advance(d time.Duration) {
	c.mu.Lock()
	c.t = c.t.Add(d)
	c.mu.Unlock()
}

func newGCM(t *testing.T, key []byte) cipher.AEAD {
	t.Helper()
	block, err := aes.NewCipher(key)
	if err != nil {
		t.Fatalf("aes.NewCipher: %v", err)
	}
	gcm, err := cipher.NewGCM(block)
	if err != nil {
		t.Fatalf("cipher.NewGCM: %v", err)
	}
	return gcm
}

func seqNonce(seq uint64, size int) []byte {
	nonce := make([]byte, size)
	binary.BigEndian.PutUint64(nonce[size-8:], seq)
	return nonce
}

func sealSeq(gcm cipher.AEAD, seq uint64, payload []byte) []byte {
	return gcm.Seal(nil, seqNonce(seq, gcm.NonceSize()), payload, nil)
}

func openSeq(gcm cipher.AEAD, seq uint64, ct []byte) error {
	_, err := gcm.Open(nil, seqNonce(seq, gcm.NonceSize()), ct, nil)
	return err
}

// TestEndToEndChallengeRekeyAndReplay exercises the full infrastructure path:
// relaxed handshake -> data plane AEAD-gated replay window -> overload cookie
// challenge/retry -> cookie rotation boundary -> key rotation with window
// reset -> old generation timeout zeroing.
func TestEndToEndChallengeRekeyAndReplay(t *testing.T) {
	period := cookie.DefaultCookiePeriod
	clock := &e2eClock{t: time.Unix(1700000000, 0).UTC()}
	p := clock.Now().UnixNano() / int64(period)
	clock.t = time.Unix(0, p*int64(period)).UTC()

	auth := cookie.NewAuthority(cookie.AuthorityConfig{Period: period, Now: clock.Now})
	gate := cookie.NewLoadGate(10)
	limiter := cookie.NewIPLimiter(cookie.IPLimiterConfig{RatePerSecond: 10000, Burst: 10000, Now: clock.Now})
	macKey := make([]byte, 32)
	for i := range macKey {
		macKey[i] = byte(i + 1)
	}
	mgr := cookie.NewManager(cookie.ManagerConfig{
		Authority: auth, Gate: gate, Limiter: limiter, MAC1Key: macKey,
	})
	ring := session.NewKeyRing(30 * time.Minute)
	window := replay.NewDefault()
	clientIP := net.ParseIP("203.0.113.200")
	hsMessage := []byte("tunnel-handshake-init-v1")
	mac1 := cookie.ComputeMAC1(macKey, hsMessage)

	processHandshake := func(cookieToken []byte) cookie.Result {
		return mgr.Process(cookie.Handshake{
			SourceIP: clientIP, Message: hsMessage, MAC1: mac1, Cookie: cookieToken,
		})
	}

	// Phase 1: queue below watermark -> direct accept; data plane works with
	// the Current session key.
	gate.UpdateDepth(4)
	if r := processHandshake(nil); r.Decision != cookie.DecisionAccept {
		t.Fatalf("relaxed handshake decision=%v", r.Decision)
	}
	current := ring.Current()
	gcm := newGCM(t, current.Key)

	for seq := uint64(1); seq <= 16; seq++ {
		ct := sealSeq(gcm, seq, []byte("data-packet"))
		res := window.Verify(seq, func(s uint64) error { return openSeq(gcm, s, ct) })
		if !res.Committed() {
			t.Fatalf("data seq %d: outcome=%v err=%v", seq, res.Outcome, res.Err)
		}
	}
	// Replay of an authenticated packet is caught by the bitmap before AEAD.
	replayCT := sealSeq(gcm, 3, []byte("data-packet"))
	if res := window.Verify(3, func(uint64) error { return openSeq(gcm, 3, replayCT) }); res.Outcome != replay.OutcomeDuplicate {
		t.Fatalf("replay seq3 outcome=%v want Duplicate", res.Outcome)
	}
	// A forged/corrupt packet fails AEAD and must not advance the window.
	badCT := sealSeq(gcm, 17, []byte("data-packet"))
	badCT[len(badCT)-1] ^= 0xFF
	if res := window.Verify(17, func(uint64) error { return openSeq(gcm, 17, badCT) }); res.Outcome != replay.OutcomeAuthFailed {
		t.Fatalf("corrupt seq17 outcome=%v want AuthFailed", res.Outcome)
	}
	if window.Last() != 16 || window.CommitCount() != 16 {
		t.Fatalf("failed AEAD polluted window: last=%d commits=%d", window.Last(), window.CommitCount())
	}
	// The authentic packet with the same sequence commits once authentication
	// succeeds.
	goodCT := sealSeq(gcm, 17, []byte("data-packet"))
	if res := window.Verify(17, func(uint64) error { return openSeq(gcm, 17, goodCT) }); !res.Committed() {
		t.Fatalf("valid seq17 after failure: %v", res.Err)
	}

	// Phase 2: queue crosses the watermark -> under-load cookie challenge.
	gate.UpdateDepth(11)
	if !gate.UnderLoad() {
		t.Fatal("gate should be under load at depth 11")
	}
	challenge := processHandshake(nil)
	if challenge.Decision != cookie.DecisionChallenge || len(challenge.Cookie) != cookie.CookieTokenLen {
		t.Fatalf("under-load first handshake decision=%v", challenge.Decision)
	}
	// Client echoes the MAC2 cookie in the retry -> admitted.
	if r := processHandshake(challenge.Cookie); r.Decision != cookie.DecisionAccept {
		t.Fatalf("cookie retry decision=%v want Accept", r.Decision)
	}
	for seq := uint64(18); seq <= 32; seq++ {
		ct := sealSeq(gcm, seq, []byte("data-packet-under-load"))
		res := window.Verify(seq, func(s uint64) error { return openSeq(gcm, s, ct) })
		if !res.Committed() {
			t.Fatalf("under-load data seq %d: %v", seq, res.Err)
		}
	}

	// Phase 3: advance the clock across the 2-minute cookie rotation boundary;
	// the old cookie is rejected and a fresh challenge is issued.
	clock.Advance(period)
	if !auth.Verify(challenge.Cookie, clientIP) {
		// Expected at the strict boundary; the manager must challenge again.
	} else {
		t.Fatal("cookie from previous period should expire at boundary")
	}
	rotatedChallenge := processHandshake(challenge.Cookie)
	if rotatedChallenge.Decision != cookie.DecisionChallenge {
		t.Fatalf("stale cookie after rotation decision=%v want Challenge", rotatedChallenge.Decision)
	}
	if r := processHandshake(rotatedChallenge.Cookie); r.Decision != cookie.DecisionAccept {
		t.Fatalf("new-period cookie retry decision=%v want Accept", r.Decision)
	}

	// Phase 4: counter-ceiling policy triggers rekey (the same procedure the
	// replay threshold signals): rotate the key ring and reset the window for
	// the new generation.
	newCurrentID := ring.Rotate(clock.Now())
	if newCurrentID != 2 {
		t.Fatalf("rotated current generation id=%d want 2", newCurrentID)
	}
	window.Reset()
	newCurrent := ring.Current()
	newGCM := newGCM(t, newCurrent.Key)

	// New generation restarts its sequence space at 1 with the new key.
	for seq := uint64(1); seq <= 8; seq++ {
		ct := sealSeq(newGCM, seq, []byte("new-generation"))
		res := window.Verify(seq, func(s uint64) error { return openSeq(newGCM, s, ct) })
		if !res.Committed() {
			t.Fatalf("new-gen seq %d: %v", seq, res.Err)
		}
	}
	// Traffic sealed with the old key cannot authenticate against the new
	// generation AEAD and therefore never touches the new window.
	oldKeyCT := sealSeq(gcm, 1, []byte("old-generation"))
	res := window.Verify(9, func(uint64) error { return openSeq(newGCM, 9, oldKeyCT) })
	if res.Outcome != replay.OutcomeAuthFailed {
		t.Fatalf("old-key packet on new gen outcome=%v want AuthFailed", res.Outcome)
	}
	if window.Last() != 8 {
		t.Fatalf("failed old-key auth polluted new window last=%d", window.Last())
	}

	// After the overlap drain TTL the Previous (generation 1) is zeroed.
	clock.Advance(31 * time.Minute)
	purged := ring.PurgeExpired(clock.Now())
	if len(purged) != 1 || purged[0] != 1 {
		t.Fatalf("purge returned %v want [1]", purged)
	}
	if _, err := ring.KeyForGeneration(1); err != session.ErrUnknownGeneration {
		t.Fatalf("old generation lookup after timeout err=%v want ErrUnknownGeneration", err)
	}
	if _, err := ring.KeyForGeneration(2); err != nil {
		t.Fatalf("current generation 2 must remain available: %v", err)
	}
}

// TestGatewayConcurrentRace drives the manager, key ring and replay window
// concurrently with real AEAD callbacks under the race detector.
func TestGatewayConcurrentRace(t *testing.T) {
	auth := cookie.NewAuthority(cookie.AuthorityConfig{})
	gate := cookie.NewLoadGate(8)
	gate.UpdateDepth(16)
	limiter := cookie.NewIPLimiter(cookie.IPLimiterConfig{RatePerSecond: 1_000_000, Burst: 1_000_000})
	macKey := make([]byte, 32)
	mgr := cookie.NewManager(cookie.ManagerConfig{Authority: auth, Gate: gate, Limiter: limiter, MAC1Key: macKey})
	ring := session.NewKeyRing(time.Hour)
	window := replay.NewDefault()
	gcm := newGCM(t, ring.Current().Key)
	mac := cookie.ComputeMAC1(macKey, []byte("race-handshake"))

	var wg sync.WaitGroup
	for g := 0; g < 8; g++ {
		wg.Add(1)
		go func(g int) {
			defer wg.Done()
			ip := net.IPv4(172, 16, byte(g), 1)
			for i := 0; i < 64; i++ {
				h := cookie.Handshake{SourceIP: ip, Message: []byte("race-handshake"), MAC1: mac}
				if i%3 == 0 {
					h.Cookie = auth.Mint(ip)
				}
				r := mgr.Process(h)
				if r.Decision == cookie.DecisionBadMAC1 {
					t.Errorf("unexpected BadMAC1")
					return
				}
				if r.Decision == cookie.DecisionChallenge && len(r.Cookie) != cookie.CookieTokenLen {
					t.Errorf("bad challenge cookie")
					return
				}

				seq := uint64(g*512 + i) // bands stay inside the 2048 window span
				ct := sealSeq(gcm, seq, []byte("race-data"))
				vr := window.Verify(seq, func(s uint64) error { return openSeq(gcm, s, ct) })
				if vr.Outcome == replay.OutcomeAuthFailed {
					t.Errorf("valid sealed packet failed AEAD: %v", vr.Err)
					return
				}
			}
			if g == 0 {
				_ = ring.Rotate(time.Now())
			}
		}(g)
	}
	wg.Wait()
}
