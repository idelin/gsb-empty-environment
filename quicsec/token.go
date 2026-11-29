package quicsec

import (
	"crypto/hmac"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"net/netip"
	"time"
)

const (
	tokenMagic   = "quicsec-avt-v1"
	tokenHMACLen = sha256.Size
)

// Token errors.
var (
	ErrTokenMalformed = errors.New("quicsec: malformed address validation token")
	ErrTokenSignature = errors.New("quicsec: address validation token signature mismatch")
	ErrTokenExpired   = errors.New("quicsec: address validation token expired")
	ErrTokenBinding   = errors.New("quicsec: address validation token does not bind this source")
	ErrTokenSecret    = errors.New("quicsec: token issuer secret must be at least 16 bytes")
)

// TokenIssuer mints and authenticates QUIC address-validation tokens
// (RFC 9000 section 8.1.3). Every token is bound to the client IP address,
// the original destination connection ID (ODCID) and an expiry timestamp,
// and is authenticated with HMAC-SHA256 so forged, truncated or replayed
// tokens from another source are rejected.
type TokenIssuer struct {
	secret []byte
	ttl    time.Duration
	now    func() time.Time
}

// NewTokenIssuer creates an issuer. secret must be at least 16 bytes and
// should contain high-entropy random data; ttl is the accepted token
// lifetime.
func NewTokenIssuer(secret []byte, ttl time.Duration) (*TokenIssuer, error) {
	if len(secret) < 16 {
		return nil, ErrTokenSecret
	}
	if ttl <= 0 {
		return nil, errors.New("quicsec: token TTL must be positive")
	}
	sec := append([]byte(nil), secret...)
	return &TokenIssuer{secret: sec, ttl: ttl, now: time.Now}, nil
}

// TTL reports the configured token lifetime.
func (i *TokenIssuer) TTL() time.Duration { return i.ttl }

// token layout (all multi-byte integers big-endian):
//
//	[0:8]   expiry Unix nanoseconds
//	[8]     IP byte length L (4 or 16)
//	[9:9+L] raw client IP
//	[9+L]   ODCID length C (0-20)
//	[...]   ODCID
//	[last 32] HMAC-SHA256(secret, tokenMagic || fields above)

func tokenFields(expiry time.Time, clientIP netip.Addr, odcid []byte) ([]byte, error) {
	if !clientIP.IsValid() {
		return nil, errors.New("quicsec: invalid client IP")
	}
	if len(odcid) > MaxConnectionIDLen {
		return nil, ErrConnectionIDLen
	}
	ip := clientIP.As16()
	ipLen := byte(16)
	if clientIP.Is4() {
		// 4-in-6 representation would let a mapped v4 address bypass a v4
		// binding; pin the on-wire length to the actual address family.
		ipLen = 4
	}
	buf := make([]byte, 0, 8+1+int(ipLen)+1+len(odcid))
	var tmp [8]byte
	binary.BigEndian.PutUint64(tmp[:], uint64(expiry.UnixNano()))
	buf = append(buf, tmp[:]...)
	buf = append(buf, ipLen)
	if ipLen == 4 {
		buf = append(buf, clientIP.AsSlice()...)
	} else {
		buf = append(buf, ip[:]...)
	}
	buf = append(buf, byte(len(odcid)))
	buf = append(buf, odcid...)
	return buf, nil
}

func (i *TokenIssuer) mac(fields []byte) []byte {
	m := hmac.New(sha256.New, i.secret)
	m.Write([]byte(tokenMagic))
	m.Write(fields)
	return m.Sum(nil)
}

// Mint creates an opaque, authenticated token for the given client address
// and original destination connection ID.
func (i *TokenIssuer) Mint(clientIP netip.Addr, odcid []byte) ([]byte, error) {
	fields, err := tokenFields(i.now().Add(i.ttl), clientIP, odcid)
	if err != nil {
		return nil, err
	}
	token := append(fields, i.mac(fields)...)
	return token, nil
}

// Verify authenticates token and checks expiry and binding to clientIP and
// odcid. It returns ErrTokenSignature on forgery/truncation, ErrTokenExpired
// when stale and ErrTokenBinding when the source does not match the token.
func (i *TokenIssuer) Verify(token []byte, clientIP netip.Addr, odcid []byte) error {
	if len(token) < 8+1+4+1+tokenHMACLen {
		return ErrTokenMalformed
	}
	sig := token[len(token)-tokenHMACLen:]
	fields := token[:len(token)-tokenHMACLen]

	expected := i.mac(fields)
	if !hmac.Equal(sig, expected) {
		return ErrTokenSignature
	}

	expNanos := int64(binary.BigEndian.Uint64(fields[:8]))
	pos := 8
	ipLen := int(fields[pos])
	pos++
	if (ipLen != 4 && ipLen != 16) || pos+ipLen > len(fields) {
		return ErrTokenMalformed
	}
	tokenIP, ok := netip.AddrFromSlice(fields[pos : pos+ipLen])
	if !ok {
		return ErrTokenMalformed
	}
	tokenIP = tokenIP.Unmap()
	pos += ipLen
	if pos >= len(fields) {
		return ErrTokenMalformed
	}
	cidLen := int(fields[pos])
	pos++
	if cidLen > MaxConnectionIDLen || pos+cidLen != len(fields) {
		return ErrTokenMalformed
	}
	tokenODCID := fields[pos : pos+cidLen]

	if i.now().UnixNano() > expNanos {
		return ErrTokenExpired
	}
	if !clientIP.IsValid() {
		return ErrTokenBinding
	}
	// Pin the address family as encoded: an IPv4 token may not be redeemed
	// from a v4-mapped IPv6 source (or vice versa), in addition to requiring
	// identical raw address bytes.
	if (ipLen == 4) != clientIP.Is4() || tokenIP != clientIP.Unmap() {
		return ErrTokenBinding
	}
	if !hmac.Equal(tokenODCID, odcid) {
		return ErrTokenBinding
	}
	return nil
}
