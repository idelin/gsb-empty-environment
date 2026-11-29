package ikev2

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"net"
	"time"
)

// cookieLayout describes the wire layout of the Data field carried inside a
// COOKIE Notify (type 16390):
//
//	8 bytes  initiator SPI
//	16 bytes random nonce
//	8 bytes issue time (unix nanoseconds, big endian)
//	1 byte  source IP length (4 for IPv4, 16 for IPv6)
//	n bytes source IP
//	32 bytes HMAC-SHA256 over all preceding bytes
const (
	cookieSPILen     = 8
	cookieNonceLen   = notifyCookieNonceLen
	cookieTimeLen    = 8
	cookieIPLenLen   = 1
	cookieMACLen     = sha256.Size
	cookieFixedLen   = cookieSPILen + cookieNonceLen + cookieTimeLen + cookieIPLenLen
	cookieMaxDataLen = cookieFixedLen + 16 + cookieMACLen
)

// StatelessCookie issues and verifies anti-amplification COOKIE notifies
// (RFC 7296 2.6) without retaining per-peer state. Two HMAC keys are kept so
// that rotation never invalidates a cookie issued seconds earlier.
type StatelessCookie struct {
	current  []byte
	previous []byte
	ttl      time.Duration
	now      func() time.Time
}

// NewStatelessCookie creates a cookie generator with fresh random keys.
func NewStatelessCookie(ttl time.Duration) (*StatelessCookie, error) {
	return NewStatelessCookieWithClock(ttl, time.Now)
}

// NewStatelessCookieWithClock behaves like NewStatelessCookie but uses the
// supplied time source, which makes expiry tests deterministic.
func NewStatelessCookieWithClock(ttl time.Duration, now func() time.Time) (*StatelessCookie, error) {
	cur := make([]byte, 32)
	prev := make([]byte, 32)
	if _, err := rand.Read(cur); err != nil {
		return nil, err
	}
	if _, err := rand.Read(prev); err != nil {
		return nil, err
	}
	return &StatelessCookie{
		current:  cur,
		previous: prev,
		ttl:      ttl,
		now:      now,
	}, nil
}

// Rotate replaces the previous key with the current one and generates a new
// current key. Cookies signed with the old current key remain verifiable until
// the next rotation.
func (c *StatelessCookie) Rotate() error {
	fresh := make([]byte, 32)
	if _, err := rand.Read(fresh); err != nil {
		return err
	}
	c.previous = c.current
	c.current = fresh
	return nil
}

func cookieMAC(key, payload []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(payload)
	return mac.Sum(nil)
}

// Issue builds the opaque Data blob for a COOKIE Notify. The token binds the
// initiator SPI, the client source address and a fresh random nonce via
// HMAC-SHA256 under the current key.
func (c *StatelessCookie) Issue(initiatorSPI [8]byte, srcIP net.IP) ([]byte, error) {
	ip := srcIP.To16()
	if ip == nil {
		return nil, ErrCookieSourceMismatch
	}
	nonce := make([]byte, cookieNonceLen)
	if _, err := rand.Read(nonce); err != nil {
		return nil, err
	}
	return c.issueWithNonce(initiatorSPI, ip, nonce), nil
}

func (c *StatelessCookie) issueWithNonce(initiatorSPI [8]byte, ip, nonce []byte) []byte {
	issuedAt := c.now().UnixNano()
	data := make([]byte, 0, cookieFixedLen+len(ip)+cookieMACLen)
	data = append(data, initiatorSPI[:]...)
	data = append(data, nonce...)
	var timeBuf [cookieTimeLen]byte
	binary.BigEndian.PutUint64(timeBuf[:], uint64(issuedAt))
	data = append(data, timeBuf[:]...)
	data = append(data, byte(len(ip)))
	data = append(data, ip...)
	data = append(data, cookieMAC(c.current, data)...)
	return data
}

// Verify validates a cookie blob presented on a retried IKE_SA_INIT request.
// It enforces expiry, source-address / SPI / nonce binding and rejects forged
// tokens. expectedNonce is the Ni payload of the retry and must match the
// nonce embedded when the cookie was issued. Both active keys are tried so a
// cookie remains valid across one Rotate call.
func (c *StatelessCookie) Verify(initiatorSPI [8]byte, srcIP net.IP, expectedNonce, data []byte) error {
	if len(data) < cookieFixedLen+cookieMACLen || len(data) > cookieMaxDataLen {
		return ErrCookieInvalid
	}
	ipLen := int(data[cookieFixedLen-1])
	if ipLen != 4 && ipLen != 16 {
		return ErrCookieInvalid
	}
	wantLen := cookieFixedLen + ipLen + cookieMACLen
	if len(data) != wantLen {
		return ErrCookieInvalid
	}
	payloadEnd := cookieFixedLen + ipLen
	payload, macSum := data[:payloadEnd], data[payloadEnd:]
	if !hmac.Equal(data[:cookieSPILen], initiatorSPI[:]) {
		return ErrCookieSPIMismatch
	}
	nonce := data[cookieSPILen : cookieSPILen+cookieNonceLen]
	if allZero(nonce) {
		return ErrCookieInvalid
	}
	if expectedNonce != nil && !hmac.Equal(nonce, expectedNonce) {
		return ErrCookieNonceMismatch
	}
	issuedUnix := int64(binary.BigEndian.Uint64(data[cookieSPILen+cookieNonceLen : cookieSPILen+cookieNonceLen+cookieTimeLen]))
	issuedAt := time.Unix(0, issuedUnix)
	now := c.now()
	if now.Sub(issuedAt) > c.ttl {
		return ErrCookieExpired
	}
	if issuedAt.After(now) {
		return ErrCookieExpired
	}
	if !hmac.Equal(cookieMAC(c.current, payload), macSum) &&
		!hmac.Equal(cookieMAC(c.previous, payload), macSum) {
		return ErrCookieInvalid
	}
	cookieIP := net.IP(data[cookieFixedLen : cookieFixedLen+ipLen])
	src := srcIP.To16()
	if src == nil || !cookieIP.Equal(src) {
		return ErrCookieSourceMismatch
	}
	return nil
}

// CookieNonce returns the random nonce embedded in an already-verified cookie.
func CookieNonce(data []byte) ([]byte, bool) {
	if len(data) < cookieSPILen+cookieNonceLen {
		return nil, false
	}
	out := make([]byte, cookieNonceLen)
	copy(out, data[cookieSPILen:cookieSPILen+cookieNonceLen])
	return out, true
}

func allZero(b []byte) bool {
	for _, v := range b {
		if v != 0 {
			return false
		}
	}
	return true
}
