package cookie

// Stateless periodic Cookie challenge authority (the MAC2 layer of the
// MAC1/MAC2 handshake challenge).
//
// A cookie is a self-contained token
//
//	[8-byte big-endian period index][32-byte HMAC-BLAKE2s tag]
//
// where the per-period key is derived from a rotating master key and the
// period index, and the tag binds the normalized source IP and period. The
// server keeps no per-cookie state: verification recomputes the tag with the
// key of the token's period. The rotation period defaults to 2 minutes.
// An optional Grace window accepts the previous period for a short overlap
// around rotation boundaries so legitimate clients are not stranded.

import (
	"crypto/rand"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"net"
	"sync"
	"time"
)

const (
	// DefaultCookiePeriod is the mandated 2-minute rotation period.
	DefaultCookiePeriod = 2 * time.Minute
	// CookieTagSize is the BLAKE2s-256 tag length.
	CookieTagSize = blake2sSize256
	// cookiePeriodBytes is the encoded period index width.
	cookiePeriodBytes = 8
	// CookieTokenLen is the full encoded cookie length.
	CookieTokenLen = cookiePeriodBytes + CookieTagSize
	// cookieDomain separates cookie-period derivation from other HMAC uses.
	cookieDomain = "prescreen.local/ps-f8aabe44e1/cookie-mac2/v1"
)

// ErrInvalidCookie is returned by integrations that want a typed rejection;
// Verify itself reports a boolean for constant-time friendly use.
var ErrInvalidCookie = errors.New("cookie: malformed, expired, or mismatched cookie")

// Clock returns the current time. Tests inject a controllable clock.
type Clock func() time.Time

// AuthorityConfig configures a CookieAuthority.
type AuthorityConfig struct {
	// Period is the key/cookie rotation period. Defaults to 2 minutes.
	Period time.Duration
	// Grace is the extra acceptance window after a period ends. Zero means
	// cookies expire exactly at the rotation boundary.
	Grace time.Duration
	// MasterKey is the 32-byte rotation master secret. A random key is
	// generated when nil/empty.
	MasterKey []byte
	// Now is the time source. Defaults to time.Now.
	Now Clock
}

// Authority mints and verifies stateless rotating cookies. It is safe for
// concurrent use.
type Authority struct {
	period time.Duration
	grace  time.Duration
	now    Clock
	master []byte

	keyMu      sync.Mutex
	periodKeys map[int64][]byte
}

// NewAuthority creates an authority from cfg, applying defaults.
func NewAuthority(cfg AuthorityConfig) *Authority {
	if cfg.Period <= 0 {
		cfg.Period = DefaultCookiePeriod
	}
	if cfg.Now == nil {
		cfg.Now = time.Now
	}
	master := make([]byte, CookieTagSize)
	if len(cfg.MasterKey) > 0 {
		if len(cfg.MasterKey) != CookieTagSize {
			panic("cookie: MasterKey must be 32 bytes")
		}
		copy(master, cfg.MasterKey)
	} else if _, err := rand.Read(master); err != nil {
		panic("cookie: failed to generate master key: " + err.Error())
	}
	return &Authority{
		period:     cfg.Period,
		grace:      cfg.Grace,
		now:        cfg.Now,
		master:     master,
		periodKeys: make(map[int64][]byte),
	}
}

// Period returns the configured rotation period.
func (a *Authority) Period() time.Duration { return a.period }

// PeriodIndex maps t to the floor period index since the Unix epoch.
func (a *Authority) PeriodIndex(t time.Time) int64 {
	return t.UnixNano() / int64(a.period)
}

// PeriodStart returns the start time of period p.
func (a *Authority) PeriodStart(p int64) time.Time {
	return time.Unix(0, p*int64(a.period)).UTC()
}

// currentPeriod is the period containing the injected clock time.
func (a *Authority) currentPeriod() int64 { return a.PeriodIndex(a.now()) }

// periodKey derives (and caches) the per-period rotating key:
// k_p = HMAC-BLAKE2s(master, domain || p).
func (a *Authority) periodKey(p int64) []byte {
	a.keyMu.Lock()
	defer a.keyMu.Unlock()
	if key, ok := a.periodKeys[p]; ok {
		return key
	}
	var encoded [cookiePeriodBytes]byte
	binary.BigEndian.PutUint64(encoded[:], uint64(p))
	message := make([]byte, 0, len(cookieDomain)+cookiePeriodBytes)
	message = append(message, cookieDomain...)
	message = append(message, encoded[:]...)
	digest := hmacBLAKE2s(a.master, message)
	key := append([]byte(nil), digest[:]...)
	a.periodKeys[p] = key
	// Bound the cache to a few recent periods. Cookie tokens from older
	// periods have already passed their expiry (period end + Grace) and can
	// never be verified again, so their derived keys need not be retained.
	current := a.currentPeriod()
	for old := range a.periodKeys {
		if old < current-3 {
			delete(a.periodKeys, old)
		}
	}
	return key
}

// ipMaterial returns the canonical IP bytes: 4 bytes for IPv4, 16 for IPv6.
func ipMaterial(ip net.IP) []byte {
	if v4 := ip.To4(); v4 != nil {
		return append([]byte(nil), v4...)
	}
	return append([]byte(nil), ip.To16()...)
}

// tagFor computes the MAC2 tag for period p and source IP.
func (a *Authority) tagFor(p int64, ip net.IP) [CookieTagSize]byte {
	key := a.periodKey(p)
	ipBytes := ipMaterial(ip)
	var encoded [cookiePeriodBytes]byte
	binary.BigEndian.PutUint64(encoded[:], uint64(p))
	message := make([]byte, 0, len(ipBytes)+cookiePeriodBytes)
	message = append(message, ipBytes...)
	message = append(message, encoded[:]...)
	return hmacBLAKE2s(key, message)
}

// Mint creates a fresh cookie token bound to src and the current period.
func (a *Authority) Mint(src net.IP) []byte {
	if src == nil {
		panic("cookie: Mint requires a non-nil source IP")
	}
	p := a.currentPeriod()
	tag := a.tagFor(p, src)
	token := make([]byte, CookieTokenLen)
	binary.BigEndian.PutUint64(token[:cookiePeriodBytes], uint64(p))
	copy(token[cookiePeriodBytes:], tag[:])
	return token
}

// Verify reports whether token is a valid, unexpired cookie minted for src.
// Comparison of the tag is constant-time. Malformed tokens return false.
func (a *Authority) Verify(token []byte, src net.IP) bool {
	if len(token) != CookieTokenLen || src == nil {
		return false
	}
	p := int64(binary.BigEndian.Uint64(token[:cookiePeriodBytes]))
	current := a.currentPeriod()
	if p > current {
		// Token from a future period (clock skew or forgery).
		return false
	}
	// A period-p cookie is valid until the end of period p plus Grace.
	expiry := a.PeriodStart(p + 1).Add(a.grace)
	if !a.now().Before(expiry) {
		return false
	}
	want := a.tagFor(p, src)
	return subtle.ConstantTimeCompare(token[cookiePeriodBytes:], want[:]) == 1
}

// VerifyWithError is Verify returning ErrInvalidCookie for integration with
// error-handling code.
func (a *Authority) VerifyWithError(token []byte, src net.IP) error {
	if !a.Verify(token, src) {
		return ErrInvalidCookie
	}
	return nil
}

// ZeroMaster overwrites the master secret and clears derived period keys. It
// is used on shutdown/key rotation to remove secret material.
func (a *Authority) ZeroMaster() {
	a.keyMu.Lock()
	defer a.keyMu.Unlock()
	for i := range a.master {
		a.master[i] = 0
	}
	for p, key := range a.periodKeys {
		for i := range key {
			key[i] = 0
		}
		delete(a.periodKeys, p)
	}
}
