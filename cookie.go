package wgverify

import (
	"crypto/rand"
	"encoding/binary"
	"net"
	"strconv"
	"sync"
	"time"
)

// CookieSaltRotation is the period after which the source-IP cookie salt is
// rotated. The previous salt remains accepted for one additional generation
// so in-flight clients are not broken by a rotation.
const CookieSaltRotation = 2 * time.Minute

// SourceEndpoint identifies the sender of a UDP frame for cookie binding.
// The cookie is bound to the source IP (as in WireGuard's anti-DoS cookie).
type SourceEndpoint struct {
	IP   net.IP
	Port uint16
}

// cookieMaterial returns the canonical IP bytes: IPv4 as 4 bytes (including
// IPv4-mapped IPv6 addresses), otherwise the 16-byte IPv6 address.
func (e SourceEndpoint) cookieMaterial() []byte {
	if ip4 := e.IP.To4(); ip4 != nil {
		return ip4
	}
	if len(e.IP) == net.IPv6len {
		return e.IP
	}
	return e.IP
}

// String renders the endpoint as "ip:port".
func (e SourceEndpoint) String() string {
	if e.Port == 0 {
		return e.IP.String()
	}
	return net.JoinHostPort(e.IP.String(), strconv.Itoa(int(e.Port)))
}

// DeriveCookie computes the source-IP cookie token for a salt:
//
//	cookie = BLAKE2s-256(CookieLabel || salt || source_ip)
func DeriveCookie(salt []byte, source SourceEndpoint) [Blake2s256Size]byte {
	return BLAKE2s256([]byte(CookieLabel), salt, source.cookieMaterial())
}

type saltRecord struct {
	id     uint64
	secret [Blake2s256Size]byte
	since  time.Time
}

// CookieAuthority issues and verifies source-IP cookies backed by a salt that
// rotates every CookieSaltRotation (2 minutes). It is safe for concurrent use.
type CookieAuthority struct {
	mu       sync.Mutex
	now      func() time.Time
	rotation time.Duration
	nextID   uint64
	current  saltRecord
	previous *saltRecord
}

// CookieOption configures a CookieAuthority (mainly for deterministic tests).
type CookieOption func(*CookieAuthority)

// WithClock overrides the time source used for salt rotation.
func WithClock(now func() time.Time) CookieOption {
	return func(a *CookieAuthority) { a.now = now }
}

// WithRotation overrides the salt rotation period.
func WithRotation(d time.Duration) CookieOption {
	return func(a *CookieAuthority) { a.rotation = d }
}

// WithInitialSalt installs a deterministic initial salt issued at at.
func WithInitialSalt(secret [Blake2s256Size]byte, at time.Time) CookieOption {
	return func(a *CookieAuthority) {
		a.current = saltRecord{id: 1, secret: secret, since: at}
		a.nextID = 2
	}
}

// NewCookieAuthority creates an authority with a random initial salt and the
// real clock.
func NewCookieAuthority(options ...CookieOption) *CookieAuthority {
	a := &CookieAuthority{
		now:      time.Now,
		rotation: CookieSaltRotation,
	}
	for _, option := range options {
		option(a)
	}
	if a.current.secret == [Blake2s256Size]byte{} {
		var secret [Blake2s256Size]byte
		if _, err := rand.Read(secret[:]); err != nil {
			panic("wgverify: cannot read random cookie salt: " + err.Error())
		}
		a.current = saltRecord{id: 1, secret: secret, since: a.now()}
		a.nextID = 2
	}
	return a
}

// Rotation returns the configured salt rotation period.
func (a *CookieAuthority) Rotation() time.Duration {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.rotation
}

// maybeRotateLocked promotes the current salt to previous and installs a fresh
// random salt once the rotation period elapsed. The caller holds a.mu.
func (a *CookieAuthority) maybeRotateLocked(now time.Time) {
	if now.Sub(a.current.since) < a.rotation {
		return
	}
	previous := a.current
	a.previous = &previous
	var secret [Blake2s256Size]byte
	if _, err := rand.Read(secret[:]); err != nil {
		panic("wgverify: cannot rotate cookie salt: " + err.Error())
	}
	a.current = saltRecord{id: a.nextID, secret: secret, since: now}
	a.nextID++
}

// CurrentCookie returns the cookie for source bound to the current salt,
// performing a rotation if due.
func (a *CookieAuthority) CurrentCookie(source SourceEndpoint) [Blake2s256Size]byte {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.maybeRotateLocked(a.now())
	return DeriveCookie(a.current.secret[:], source)
}

// VerifyMAC2 validates the MAC2 field of a Type 1/2 frame against the cookie
// derived from source using either the current or the previous (grace) salt at
// the supplied verification time.
func (a *CookieAuthority) VerifyMAC2At(frame []byte, source SourceEndpoint, now time.Time) bool {
	a.mu.Lock()
	a.maybeRotateLocked(now)
	current := a.current.secret
	var previousSecret *[Blake2s256Size]byte
	if a.previous != nil {
		prev := a.previous.secret
		previousSecret = &prev
	}
	a.mu.Unlock()

	currentCookie := DeriveCookie(current[:], source)
	if VerifyMAC2(frame, currentCookie[:]) {
		return true
	}
	if previousSecret != nil {
		previousCookie := DeriveCookie(previousSecret[:], source)
		if VerifyMAC2(frame, previousCookie[:]) {
			return true
		}
	}
	return false
}

// VerifyMAC2 is the clock-driven wrapper around VerifyMAC2At.
func (a *CookieAuthority) VerifyMAC2(frame []byte, source SourceEndpoint) bool {
	return a.VerifyMAC2At(frame, source, a.now())
}

// BuildCookieReplyAt constructs a strict 64-byte Type 3 Cookie Reply
// challenge at time now, echoing receiverIndex (the sender index from the
// challenged handshake) and carrying the current source-IP cookie token plus a
// fresh 24-byte nonce.
func (a *CookieAuthority) BuildCookieReplyAt(receiverIndex uint32, source SourceEndpoint, now time.Time) []byte {
	a.mu.Lock()
	a.maybeRotateLocked(now)
	cookie := DeriveCookie(a.current.secret[:], source)
	a.mu.Unlock()
	frame := make([]byte, CookieReplySize)
	frame[frameTypeByteOffset] = byte(FrameTypeCookieReply)
	// reserved_zero at offsets 1..3 stays zero.
	binary.LittleEndian.PutUint32(frame[CookieReceiverIndexOffset:], receiverIndex)
	var nonce [CookieNonceSize]byte
	if _, err := rand.Read(nonce[:]); err != nil {
		panic("wgverify: cannot read cookie reply nonce: " + err.Error())
	}
	copy(frame[CookieNonceOffset:CookieNonceOffset+CookieNonceSize], nonce[:])
	copy(frame[CookieTokenOffset:CookieTokenOffset+CookieTokenSize], cookie[:])
	return frame
}

// BuildCookieReply is the clock-driven wrapper around BuildCookieReplyAt.
func (a *CookieAuthority) BuildCookieReply(receiverIndex uint32, source SourceEndpoint) []byte {
	return a.BuildCookieReplyAt(receiverIndex, source, a.now())
}
